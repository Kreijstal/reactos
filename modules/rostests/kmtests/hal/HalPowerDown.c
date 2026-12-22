/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite HalReturnToFirmware(HalPowerDownRoutine) test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>
#include <ndk/halfuncs.h>

/*
 * HalReturnToFirmware(HalPowerDownRoutine) enters ACPI S5 through the PM1
 * control registers, as the Windows HAL does, and resets the machine only
 * when that did not take. The test does not come back either way, so the
 * verdict is the host's: the virtual machine must power off (QEMU reports a
 * guest shutdown and exits), not reset. Run it alone, with QEMU told to pause
 * on a reset (-action reboot=pause), and check that QEMU exited.
 */
START_TEST(HalPowerDown)
{
    trace("Powering the machine off through HalReturnToFirmware\n");
    HalReturnToFirmware(HalPowerDownRoutine);
    ok(FALSE, "HalReturnToFirmware(HalPowerDownRoutine) returned\n");
}
