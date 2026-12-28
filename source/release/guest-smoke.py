#!/usr/bin/env python3
"""Boot a throwaway ARM64 VM over a read-only release image to test first login.

The overlay changes only the owner's FAT slot and the physical NIC naming
fixture before boot. No SSH user key is injected directly into the OS.
Real RK3576 peripherals and firmware are outside this test.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import secrets
import socket
import stat
import subprocess as sp
import tempfile
import time

HERE = Path(__file__).resolve().parent
API = runpy.run_path(str(HERE/"r76s-setup.py"))
SLOT = runpy.run_path(str(HERE/"installer/slot.py"))
MIB = 1 << 20


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def run(*command, **opts):
    return sp.run([str(x) for x in command], check=True, capture_output=True, **opts).stdout


def patch_qcow(qcow, off, data):
    # Always a temporary sidecar. qemu-io opens QCOW, never the raw parent.
    part = qcow.parent/"part"
    part.write_bytes(data)
    try:
        run("qemu-io", "-f", "qcow2", "-c", f"write -s {part} {off} {len(data)}", qcow)
    finally:
        part.unlink()


def fixture(raw, qcow, slot):
    with raw.open("rb") as source:
        pos = SLOT["locate"](source.fileno(), API["blank"]())
        patch_qcow(qcow, pos, slot)
        rule = "etc/udev/rules.d/70-r76s-net.rules"
        offset = 528*MIB
        fs = f"{raw}?offset={offset}"
        block, = run("debugfs", "-R", "blocks /"+rule, fs).split()
        data = run("debugfs", "-R", "cat /"+rule, fs)
        start = offset + 4096*int(block)
        source.seek(start)
        page = source.read(4096)
        require(0 < len(data) < 4096 and page.startswith(data), "physical rule layout")
        lines = "".join(f'SUBSYSTEM=="net", ACTION=="add", KERNELS=="virtio*", ATTR{{address}}=="52:54:00:76:00:0{i}", NAME:="{port}"\n'
                        for i, port in ((1, "lan"), (2, "wan"))).encode()
        require(len(lines) <= len(data), "virtio rule too long")
        patch_qcow(qcow, start, lines.ljust(len(data), b"\n")+page[len(data):])


def wait_port(proc, ports, limit):
    # SLIRP can offer its next DHCP lease when an emulated board reboots.
    # Use only the two explicit loopback forwards owned by this VM.
    deadline = time.monotonic()+limit
    while time.monotonic() < deadline and proc.poll() is None:
        for forwarded in ports:
            try:
                with socket.create_connection(("127.0.0.1", forwarded), timeout=3) as s:
                    if s.recv(256).startswith(b"SSH-"):
                        return forwarded
            except OSError:
                pass
        time.sleep(2)
    raise RuntimeError("No guest SSH banner on either VM lease")


def post_request(port, address, resource, ca, post=None, csrf=None):
    import ssl
    import http.client
    base = "https://"+address
    context = ssl.create_default_context(cafile=str(ca))
    client = http.client.HTTPSConnection(address,443,context=context,timeout=15)
    client.sock = context.wrap_socket(socket.create_connection(("127.0.0.1",port),timeout=15),
                                      server_hostname=address)
    try:
        headers={"Host":address,"Origin":base,"Accept":"application/json"}
        if post is None:
            client.request("GET",resource,headers=headers)
        else:
            headers["X-R76S-CSRF"]=csrf
            headers["Content-Type"]="application/json"
            client.request("POST",resource,body=json.dumps(post),headers=headers)
        reply = client.getresponse()
        body=reply.read()
        return reply.status,json.loads(body) if resource.startswith("/api/") else body
    finally:
        client.close()


def web_owner(tmp, port, edition, password, proc, status):
    # Both connections are strictly loopback host forwards of this test VM.
    # Pin its ephemeral certificate and verify the guest's subjectAltName.
    import ssl
    addr = "10.0.2.15"
    ca = tmp/"local-setup-ca.pem"
    deadline=time.monotonic()+480
    while time.monotonic() < deadline and proc.poll() is None:
        try:
            ca.write_text(ssl.get_server_certificate(("127.0.0.1",port),timeout=4))
            code, meta=post_request(port,addr,"/api/status",ca)
            require(code == 200 and meta["edition"]==edition,"wrong web edition")
            if meta["ready"]:
                break
        except OSError:
            pass
        time.sleep(3)
    else:
        raise RuntimeError("VM did not present the unclaimed page with a released GPIO key")
    status("PASS web TLS, LAN bridge, empty account and live virtual K1 detected")
    code,html=post_request(port,addr,"/",ca)
    require(code==200 and b'enroll.js' in html,"setup page")
    csrf=meta["csrf"]
    code,response=post_request(port,addr,"/api/start",ca,{"password":password.decode()},csrf)
    require(code==200 and response.get("timeout")==40,"setup did not start")
    data={"token":response["token"]}
    time.sleep(0.5)
    def state():
        code, msg = post_request(port,addr,"/api/check",ca,data,csrf)
        require(code==200,"web enrollment not active")
        return msg["state"]
    require(state()=="waiting","physical confirmation required")
    # Exercise QEMU's emulated PL061 GPIO line. No test hooks in the product.
    with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as conn:
        conn.settimeout(8)
        conn.connect(str(tmp/"gpio"))
        for value in (1,0):
            conn.sendall(f"set_irq_in /machine/unattached/device[9] unnamed-gpio-in 3 {value}\n".encode())
            require(conn.recv(64).startswith(b"OK"),"virtual GPIO")
            time.sleep(0.8)
    for _ in range(5):
        if state()=="done":
            status("PASS virtual K1 press, release, browser claim")
            return
        time.sleep(0.5)
    raise RuntimeError("virtual GPIO event not accepted")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path)
    parser.add_argument("edition", choices=("pve","debian"))
    parser.add_argument("mode", choices=("password","key","web"))
    parser.add_argument("--port", type=int, default=22761)
    args = parser.parse_args()
    os.umask(0o077)
    e, port = args.edition,args.port
    b = args.base.resolve(strict=True)
    raw = b/"images"/(e+".img")
    kernel = b/"images"/(e+"-boot")/"lts/Image"
    rid = (b/"images"/(e+".partuuid")).read_text().strip()
    require(b.is_relative_to("/build") and stat.S_ISREG(raw.lstat().st_mode), "regular build image required")
    require(1024 < port < 65532, "use a high loopback port")
    log = b/"logs"/f"virt-{e}-{args.mode}-{port}.log"
    t = time.monotonic()

    def status(msg):
        print(e, args.mode, int(time.monotonic()-t), msg, flush=True)

    with tempfile.TemporaryDirectory(dir=b, prefix=".login-") as name:
        tmp = Path(name)
        qcow = tmp/"session.qcow2"
        run("qemu-img","create","-q","-f","qcow2","-F","raw","-b",raw,qcow,"12G")
        ssh = ["ssh","-F","/dev/null","-p",str(port),"-o","ConnectTimeout=20",
               "-o","UserKnownHostsFile="+str(tmp/"hosts"),"-o","StrictHostKeyChecking=accept-new",
               "-o","IdentitiesOnly=yes","-o","IdentityAgent=none","-o","LogLevel=ERROR",
               "-o","NumberOfPasswordPrompts=1"]
        env = os.environ.copy()
        password = secrets.token_urlsafe(24).encode()
        if args.mode in ("password","web"):
            hashed = run("openssl","passwd","-6","-stdin",input=password+b"\n").strip().decode()
            seed = API["encode"]("password",hashed)
            ask = tmp/"ask"
            (tmp/"one-use").write_bytes(password+b"\n")
            ask.write_text('#!/bin/sh\nexec cat "$(dirname "$0")/one-use"\n')
            ask.chmod(0o700)
            env.update(SSH_ASKPASS=str(ask), SSH_ASKPASS_REQUIRE="force", DISPLAY=":0")
            ssh += ["-o","PreferredAuthentications=password"]
        else:
            key = tmp/"guest"
            run("ssh-keygen","-q","-t","ed25519","-N","","-C","r76s-ephemeral","-f",key)
            seed = API["public_key"](key.with_suffix(".pub"))
            ssh += ["-i",str(key),"-o","BatchMode=yes","-o","PreferredAuthentications=publickey"]
        fixture(raw, qcow, API["blank"]() if args.mode == "web" else seed)
        ssh += ["root@127.0.0.1"]

        def remote(command, timeout=50):
            return run(*ssh,command,env=env,stdin=sp.DEVNULL,start_new_session=True,timeout=timeout)

        cmd = ["qemu-system-aarch64","-M","virt,gic-version=2,virtualization=on,highmem=on",
               "-cpu","cortex-a72","-accel","tcg,thread=multi","-smp","4","-m","3072",
               "-nodefaults","-display","none","-serial","stdio","-monitor","none",
               "-drive",f"if=none,id=os,format=qcow2,file={qcow},cache=writeback,discard=unmap",
               "-device","virtio-blk-pci,drive=os","-device","virtio-rng-pci",
               "-netdev",f"user,id=m,restrict=on,hostfwd=tcp:127.0.0.1:{port}-:22,hostfwd=tcp:127.0.0.1:{port+1}-:8006,hostfwd=tcp:127.0.0.1:{port+2}-:443,"
                          f"hostfwd=tcp:127.0.0.1:{port+3}-10.0.2.16:22,hostfwd=tcp:127.0.0.1:{port+4}-10.0.2.16:8006",
               "-device","virtio-net-pci,romfile=,netdev=m,mac=52:54:00:76:00:01",
               "-netdev","user,id=w,restrict=on,net=10.1.7.0/24",
               "-device","virtio-net-pci,romfile=,netdev=w,mac=52:54:00:76:00:02",
               "-kernel",str(kernel),"-append",f"root=PARTUUID={rid} rootwait rootfstype=ext4 rw apparmor=1 security=apparmor console=ttyAMA0,115200n8 loglevel=5 systemd.show_status=1 systemd.default_timeout_start_sec=900s"]
        if args.mode == "web":
            dtb = tmp/"virt.dtb"
            dump = list(cmd)
            dump[2] += ",dumpdtb="+str(dtb)
            run(*dump)
            run("fdtput", "-t","x",dtb,"/gpio-keys/poweroff","linux,code","198")
            run("fdtput", "-t","i",dtb,"/gpio-keys/poweroff","debounce-interval","50")
            cmd += ["-dtb",str(dtb),"-qtest",f"unix:{tmp}/gpio,server=on,wait=off","-qtest-log","/dev/null"]
        with log.open("xb") as out:
            vm = sp.Popen(cmd, stdout=out, stderr=out, stdin=sp.DEVNULL)
        try:
            for cycle in range(2):
                status(f"waiting for isolated ARM64 VM boot {cycle+1}")
                if args.mode == "web" and cycle == 0:
                    web_owner(tmp,port+2,e,password,vm,status)
                selected = wait_port(vm, (port, port+3) if cycle else (port,), 505)
                ssh[4] = str(selected)
                status("SSH banner received on "+("first" if selected == port else "second")+" VM lease")
                ok = remote("set -eu; test ! -e /etc/r76s/unenrolled; test \"$(cat /etc/r76s/public-release)\" = R13-RC7.1; "
                            "test \"$(cat /etc/r76s/edition)\" = "+e+"; mountpoint -q /boot/firmware; "
                            "systemctl is-active --quiet ssh; test -s /etc/hostid; "
                            "test \"$(sha256sum /boot/firmware/R76S.CFG | cut -d' ' -f1)\" = "+hashlib.sha256(API["blank"]()).hexdigest()+"; "
                            "test \"$(sha256sum /usr/local/lib/librknnrt.so|cut -d' ' -f1)\" = 4b6cc575bedf8952b13db4b1190fa3b3d2ac213f00be774ff6ccd19d651970c0; "
                            "grep -q '^root:' /etc/shadow; cat /proc/sys/kernel/random/boot_id")
                require(ok.strip() and (cycle == 0 or boot != ok), "VM did not reboot")
                boot = ok
                status("PASS SSH login, enrollment consumed, empty FAT slot, hostid and RKNN hash")
                remote("set -eu; test -n \"$(ip -4 -o addr show scope global dev vmbr0)\"; "
                       "test -z \"$(ip -4 -o addr show scope global dev vmbr1)\"; "
                       "test -z \"$(ip -6 -o addr show scope global dev vmbr1)\"; "
                       "test \"$(stat -c %s /etc/hostid)\" = 4; "
                       "for i in $(seq 1 90); do test ! -f /var/lib/r76s/expanded || exit 0; sleep 2; done; exit 1",
                       timeout=210)
                status("PASS LAN IPv4, address-free WAN, four-byte hostid and completed root growth")
                floor = remote("systemctl show r76s-rtc-floor.service -p Result --value").strip()
                if floor != b"success":
                    status("First clock checkpoint result: "+floor.decode("ascii", "replace"))
                remote("systemctl start r76s-rtc-floor.service && "
                       "test \"$(systemctl show r76s-rtc-floor.service -p Result --value)\" = success")
                status("PASS local clock checkpoint service execution")
                net = remote("ip -4 -o addr show scope global dev vmbr0 | awk '{print $4}'; "
                             "cat /sys/class/net/lan/address /sys/class/net/vmbr0/address").strip().splitlines()
                require(len(net)==3, "missing virtual LAN or bridge")
                if cycle == 0:
                    first_net = net
                else:
                    status("Virtual NIC and bridge MACs unchanged: "+str(first_net[1:]==net[1:]))
                    status("Virtual DHCP lease unchanged: "+str(first_net[0]==net[0]))
                if e == "pve":
                    if cycle == 0 and args.mode == "key":
                        run(*ssh,"chpasswd",env=env,input=b"root:"+password+b"\n",timeout=60)
                    remote("for i in $(seq 1 125); do if systemctl is-active --quiet pveproxy && "
                           "systemctl is-active --quiet pvedaemon && test -s /etc/pve/pve-root-ca.pem; "
                           "then exit 0; fi; sleep 2; done; exit 1", timeout=310)
                    ca = tmp/"ca.pem"
                    ca.write_bytes(remote("cat /etc/pve/pve-root-ca.pem"))
                    url = f"https://r76s-pve:{selected+1}"
                    curl = ["curl","--noproxy","*","--resolve",f"r76s-pve:{selected+1}:127.0.0.1",
                            "--cacert",str(ca),"--fail","--silent","--max-time","60",
                            "--retry","12","--retry-all-errors","--retry-connrefused","--retry-delay","3"]
                    page=run(*curl,url+"/")
                    require(b'proxmox' in page.lower(),"PVE panel")
                    ticket=json.loads(run(*curl,url+"/api2/json/access/ticket","--data-urlencode","username=root@pam",
                                          "--data-urlencode","password@-",input=password))["data"]
                    require(ticket.get("username")=="root@pam" and ticket.get("ticket"),"PVE PAM login")
                    status("PASS guest CA, PVE web, root@pam authenticated")
                if cycle == 0:
                    remote("systemctl --no-block reboot")
                    for _ in range(100):
                        try:
                            with socket.create_connection(("127.0.0.1", port), timeout=1) as probe:
                                if not probe.recv(256).startswith(b"SSH-"):
                                    break
                        except OSError:
                            break
                        time.sleep(2)
                    else:
                        raise RuntimeError("Previous guest did not shut down")
                    time.sleep(4)
            remote("systemctl --no-block poweroff")
            require(vm.wait(timeout=180)==0, "VM shutdown")
            status("PASS 2 boots, distinct boot IDs and graceful poweroff")
        finally:
            if vm.poll() is None:
                vm.terminate()
                try:
                    vm.wait(timeout=8)
                except sp.TimeoutExpired:
                    vm.kill()
                    vm.wait()


if __name__=="__main__":
    main()
