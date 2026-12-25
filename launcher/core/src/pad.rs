//! Controller detection for the launcher's Controller layout row: whether a Sony pad
//! (DualShock 3/4, DualSense; HID vendor 054C) is connected, so the Auto layout's
//! picture shows the PlayStation icons the game will auto-detect.

/// Whether a Sony HID game controller is connected (the game's own auto-detection,
/// shared/input/ps_buttons.cpp). False on other platforms.
#[cfg(windows)]
pub fn sony_pad_connected() -> bool {
    use windows_sys::Win32::UI::Input::{
        GetRawInputDeviceInfoW, GetRawInputDeviceList, RAWINPUTDEVICELIST, RID_DEVICE_INFO, RIDI_DEVICEINFO,
        RIM_TYPEHID,
    };
    const SONY: u32 = 0x054C;
    unsafe {
        let mut count: u32 = 0;
        if GetRawInputDeviceList(
            std::ptr::null_mut(),
            &mut count,
            std::mem::size_of::<RAWINPUTDEVICELIST>() as u32,
        ) != 0
            || count == 0
        {
            return false;
        }
        let mut devices = vec![RAWINPUTDEVICELIST::default(); count as usize];
        let got = GetRawInputDeviceList(
            devices.as_mut_ptr(),
            &mut count,
            std::mem::size_of::<RAWINPUTDEVICELIST>() as u32,
        );
        if got == u32::MAX {
            return false;
        }
        devices.truncate(got as usize);
        for device in &devices {
            if device.dwType != RIM_TYPEHID {
                continue;
            }
            let mut info = RID_DEVICE_INFO::default();
            info.cbSize = std::mem::size_of::<RID_DEVICE_INFO>() as u32;
            let mut size = info.cbSize;
            let r = GetRawInputDeviceInfoW(
                device.hDevice,
                RIDI_DEVICEINFO,
                (&mut info as *mut RID_DEVICE_INFO).cast(),
                &mut size,
            );
            if r == u32::MAX {
                continue;
            }
            let hid = info.Anonymous.hid;
            if hid.usUsagePage == 1 && (hid.usUsage == 4 || hid.usUsage == 5) && hid.dwVendorId == SONY {
                return true;
            }
        }
        false
    }
}

#[cfg(not(windows))]
pub fn sony_pad_connected() -> bool {
    false
}
