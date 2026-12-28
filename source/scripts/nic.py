#!/usr/bin/env python3
"""Carry Cooluc's multi-queue setup and four LED words to the current Realtek tree."""
from pathlib import Path
import re
import sys

driver = Path(sys.argv[1])
makefile = driver / "Makefile"
text = makefile.read_text()
for symbol, value in {
    "CONFIG_ASPM": "n",
    "ENABLE_MULTIPLE_TX_QUEUE": "y",
    "ENABLE_RSS_SUPPORT": "y",
    "ENABLE_PTP_SUPPORT": "y",
    "ENABLE_EEE": "n",
}.items():
    text, count = re.subn(r"(?m)^" + symbol + r" = [yn]$", f"{symbol} = {value}", text)
    assert count == 1, symbol
makefile.write_text(text.replace("EXTRA_CFLAGS", "ccflags-y"))

def edit(name, edits):
    path = driver / name
    text = path.read_text()
    for old, new in edits:
        assert text.count(old) == 1, old
        text = text.replace(old, new)
    path.write_text(text)

edit("r8125_ptp.c", [
    ("                hrtimer_init(&tp->pps_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);",
     """#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
                hrtimer_setup(&tp->pps_timer, rtl8125_phy_hrtimer_for_pps,
                              CLOCK_MONOTONIC, HRTIMER_MODE_REL);
#else
                hrtimer_init(&tp->pps_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);"""),
    ("                tp->pps_timer.function = rtl8125_phy_hrtimer_for_pps;",
     "                tp->pps_timer.function = rtl8125_phy_hrtimer_for_pps;\n#endif"),
])
edit("r8125_n.c", [
    ("#include <linux/etherdevice.h>", "#include <linux/etherdevice.h>\n#include <linux/property.h>"),
    ("        rtl8125_backup_led_select(tp);", """        rtl8125_backup_led_select(tp);
        {
                u32 value[4];
                int led;
                if (!device_property_read_u32_array(&tp->pci_dev->dev,
                                                     "realtek,led-data", value, 4)) {
                        for (led = 0; led < 4; led++)
                                tp->BackupLedSel[led] = value[led] & 0xffff;
                        rtl8125_restore_led_select(tp);
                }
        }"""),
    ("        *(u16*)&mac_addr[4] = RTL_R16(tp, BACKUP_ADDR1_8125);", """        *(u16*)&mac_addr[4] = RTL_R16(tp, BACKUP_ADDR1_8125);

        /* Accept a valid per-port address inserted by U-Boot if provided. */
        {
                u8 platform_addr[ETH_ALEN];
                if (!eth_platform_get_mac_address(&tp->pci_dev->dev, platform_addr) &&
                    is_valid_ether_addr(platform_addr))
                        ether_addr_copy(mac_addr, platform_addr);
        }"""),
])
