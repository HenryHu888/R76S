(() => {
  "use strict";

  const get = id => document.getElementById(id);
  const form = get("enroll");
  const password = get("password");
  const confirm = get("confirm");
  const retry = get("retry");
  const alerts = {
    busy: ["其他人正在设置", "请不要按设备上的任何按键。等对方完成操作后，再检查设备状态。"],
    invalid: ["设置未被接受", "请按密码规则重新输入，再提交一次。"],
    unavailable: ["设备暂时不可用", "请不要按键。稍后重新检查设备状态。"],
    expired: ["确认已超时", "本次请求已失效，请重新设置密码。"],
    closed: ["首次设置已关闭", "设备已停止接受首次设置请求。若已完成设置，请使用 root 登录。"],
    blocked: ["本次请求被拒绝", "请不要按键。请通过设备的局域网地址打开此页，稍后重试。"],
    connection: ["暂时无法确认设备状态", "请不要按键。检查与设备的网络连接后，再重新检查。"]
  };
  let edition = "";
  let csrf = "";
  let token = "";
  let phase = "";
  let generation = 0;
  let pollTimer, clockTimer, controller;
  let deadline = 0;

  function clearFeedback() {
    get("feedback").hidden = true;
    get("feedback").textContent = "";
    password.removeAttribute("aria-invalid");
    confirm.removeAttribute("aria-invalid");
  }

  function stop() {
    generation++;
    clearTimeout(pollTimer);
    clearInterval(clockTimer);
    if (controller) controller.abort();
    controller = undefined;
    csrf = token = "";
    password.value = confirm.value = "";
    clearFeedback();
    get("waiting").hidden = true;
    get("instruction").textContent = "";
    get("remaining").textContent = "";
  }

  function show(next, heading, message) {
    phase = next;
    get("heading").textContent = heading;
    get("message").textContent = message;
    form.hidden = next !== "ready";
    get("submit").disabled = next !== "ready";
    retry.hidden = next !== "retry";
    get("waiting").hidden = next !== "waiting";
    get("success").toggleAttribute("hidden", next !== "done");
    get("login").hidden = next !== "done" || edition !== "pve";
    get("ssh").hidden = next !== "done" || edition !== "debian";
  }

  function fail(reason) {
    stop();
    const key = typeof reason === "string" && Object.hasOwn(alerts, reason) ? reason : "connection";
    retry.textContent = key === "expired" || key === "invalid" ? "重新设置" : "重新检查";
    show("retry", ...alerts[key]);
  }

  async function api(endpoint, data) {
    const ac = new AbortController();
    controller = ac;
    const timer = setTimeout(() => ac.abort(), 7000);
    try {
      const options = {
        method: data ? "POST" : "GET",
        mode: "same-origin",
        credentials: "same-origin",
        cache: "no-store",
        redirect: "error",
        referrerPolicy: "same-origin",
        headers: { Accept: "application/json" },
        signal: ac.signal
      };
      if (data) {
        options.headers["Content-Type"] = "application/json";
        options.headers["X-R76S-CSRF"] = csrf;
        options.body = JSON.stringify(data);
      }
      const response = await fetch("/api/" + endpoint, options);
      const result = await response.json();
      if (!result || typeof result !== "object" || Array.isArray(result)) throw "connection";
      if (response.status !== 200 || "error" in result) throw result.error;
      return result;
    } finally {
      clearTimeout(timer);
      if (controller === ac) controller = undefined;
    }
  }

  function validKey(value) {
    return typeof value === "string" && value.trim().length > 0;
  }

  async function load() {
    stop();
    const session = generation;
    get("edition").hidden = true;
    show("loading", "首次设置", "正在检查设备状态…");
    try {
      const data = await api("status");
      if (generation !== session) return;
      if (!["pve", "debian"].includes(data.edition) || typeof data.ready !== "boolean") throw "connection";
      edition = data.edition;
      get("edition").textContent = edition === "pve" ? "PVE" : "Debian";
      get("edition").hidden = false;
      if (!data.ready) {
        retry.textContent = "刷新状态";
        show("retry", "设备尚未就绪", "请松开设备上的 K1 按键，稍后刷新状态。");
        return;
      }
      if (!validKey(data.csrf)) throw "connection";
      csrf = data.csrf;
      show("ready", "设置管理员密码", edition === "pve"
        ? "登录名为 root。登录 PVE 时，认证域请选择 Linux PAM。"
        : "登录名为 root。设置完成后，可通过 SSH 登录这台设备。");
    } catch (error) {
      if (generation === session) fail(error);
    }
  }

  function done() {
    stop();
    const host = window.location.hostname;
    if (edition === "pve") {
      get("login").href = "https://" + host + ":8006/";
      show("done", "管理员密码已设置", "请使用 root 和刚设置的密码登录 PVE，认证域选择 Linux PAM。");
    } else {
      get("ssh").textContent = "ssh root@" + host.replace(/^\[|\]$/g, "");
      show("done", "管理员密码已设置", "在同一局域网的电脑上打开终端，运行以下命令，再输入刚设置的密码。");
    }
  }

  function updateClock() {
    const seconds = Math.max(0, Math.min(40, Math.ceil((deadline - Date.now()) / 1000)));
    if (!seconds) {
      clearInterval(clockTimer);
      get("instruction").textContent = "";
      show("finishing", "正在核对结果", "确认时间已结束，请不要再按键。");
      return;
    }
    get("remaining").textContent = seconds + " 秒";
    get("countdown").value = seconds;
  }

  async function check(session) {
    if (generation !== session) return;
    const start = Date.now();
    try {
      const data = await api("check", { token });
      if (generation !== session) return;
      if (data.state === "done") return done();
      if (data.state === "expired") return fail("expired");
      if (data.state !== "waiting") throw "connection";
      if (Date.now() >= deadline) return fail("expired");
      // Keep just one request in flight, even when the network is slow.
      pollTimer = setTimeout(() => check(session), Math.max(0, start + 1000 - Date.now()));
    } catch (error) {
      if (generation === session) fail(error);
    }
  }

  function invalid(input, text) {
    input.setAttribute("aria-invalid", "true");
    get("feedback").textContent = text;
    get("feedback").hidden = false;
    input.focus();
  }

  form.addEventListener("submit", async event => {
    event.preventDefault();
    if (phase !== "ready") return;
    clearFeedback();
    if (password.value.length < 12 || password.value.length > 128 ||
        /[^\x20-\x7e]|:/.test(password.value) || password.value.trim() !== password.value) {
      return invalid(password, "请按上面的规则设置密码。");
    }
    if (password.value !== confirm.value) return invalid(confirm, "两次输入的密码不一致，请重新确认。");
    const session = generation;
    show("starting", "正在提交设置", "请稍候，暂时不要按键。");
    try {
      const pending = api("start", { password: password.value });
      password.value = confirm.value = "";
      const data = await pending;
      if (generation !== session) return;
      if (!validKey(data.token) || data.timeout !== 40) throw "connection";
      token = data.token;
      deadline = Date.now() + 40000;
      get("instruction").textContent = "请确认是 K1，不要按 MASK，也不要长按。";
      show("waiting", "请在设备上确认", "请在 40 秒内短按 K1 约 1 秒，然后松开。");
      updateClock();
      clockTimer = setInterval(updateClock, 1000);
      pollTimer = setTimeout(() => check(session), 1000);
    } catch (error) {
      if (generation === session) fail(error);
    }
  });
  form.addEventListener("input", clearFeedback);
  retry.addEventListener("click", load);
  window.addEventListener("pagehide", () => {
    stop();
    show("loading", "首次设置", "正在检查设备状态…");
  });
  window.addEventListener("pageshow", event => { if (event.persisted) load(); });
  load();
})();
