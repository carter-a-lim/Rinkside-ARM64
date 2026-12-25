//! Controller detection for the launcher's Controller layout row: the kind of pad
//! connected (Sony -> PlayStation, Nintendo/Switch-style -> Switch, else Xbox), so the
//! Auto layout's picture shows the icons the game will use.  It deliberately does not
//! infer an input remap from that presentation category: the same VID/PID can be exposed
//! through different drivers with different button orders.  A verified device profile or
//! the player's Custom mapping is required before changing gameplay input.

/// The kind of controller connected, for the Auto layout's picture and icons.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum PadKind {
    Xbox,
    PlayStation,
    Switch,
}

const SONY: u32 = 0x054C;
const NINTENDO: u32 = 0x057E;
const POWERA: u32 = 0x20D6;
const POWERA_CORE_SWITCH: u32 = 0xA711;
/// Captured on the direct Windows SDL/ReX path from a PowerA Core (Plus) Wired
/// Controller: physical B/A/Y/X arrives as X/A/Y/B.  This maps it back to the
/// game's position-based A/B/X/Y actions.  Do not apply it when a virtual Xbox
/// device is also present; that path has already translated the buttons.
const POWERA_CORE_SWITCH_REMAP: &str =
    "B,Y,A,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT";
const MICROSOFT: u32 = 0x045E;
const XBOX_360: u32 = 0x028E;

/// A Switch-style pad: Nintendo's own (vendor 057E) or PowerA's Core (Plus) Wired
/// Controller (20D6:A711), which reports the Switch wired HID order.
fn is_switch_pad(vendor: u32, product: u32) -> bool {
    vendor == NINTENDO || (vendor == POWERA && product == POWERA_CORE_SWITCH)
}

/// The HID game controllers connected: (vendor, product) of every device on usage page 1,
/// usage 4 (gamepad) or 5 (joystick).
#[cfg(windows)]
pub fn hid_gamepads() -> Vec<(u32, u32)> {
    use windows_sys::Win32::UI::Input::{
        GetRawInputDeviceInfoW, GetRawInputDeviceList, RAWINPUTDEVICELIST, RID_DEVICE_INFO, RIDI_DEVICEINFO,
        RIM_TYPEHID,
    };
    let mut out = Vec::new();
    unsafe {
        let mut count: u32 = 0;
        if GetRawInputDeviceList(
            std::ptr::null_mut(),
            &mut count,
            std::mem::size_of::<RAWINPUTDEVICELIST>() as u32,
        ) != 0
            || count == 0
        {
            return out;
        }
        let mut devices = vec![RAWINPUTDEVICELIST::default(); count as usize];
        let got = GetRawInputDeviceList(
            devices.as_mut_ptr(),
            &mut count,
            std::mem::size_of::<RAWINPUTDEVICELIST>() as u32,
        );
        if got == u32::MAX {
            return out;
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
            if hid.usUsagePage == 1 && (hid.usUsage == 4 || hid.usUsage == 5) {
                out.push((hid.dwVendorId, hid.dwProductId));
            }
        }
    }
    out
}

/// The kind of controller from the connected HID gamepads' (vendor, product) ids.
#[cfg(windows)]
fn kind_of(pads: &[(u32, u32)]) -> PadKind {
    // Sony first, whatever the order the devices come in (the game's own detection scans
    // every device too), then any pad that is not a Switch pad (the game sees it), then
    // Switch, else Xbox.
    if pads.iter().any(|&(vendor, _)| vendor == SONY) {
        return PadKind::PlayStation;
    }
    let mut switch = false;
    for &(vendor, product) in pads {
        if is_switch_pad(vendor, product) {
            switch = true;
        } else {
            return PadKind::Xbox;
        }
    }
    if switch { PadKind::Switch } else { PadKind::Xbox }
}

/// The connected controller's kind: PlayStation for a Sony pad (HID vendor 054C), Switch
/// for a Nintendo pad (vendor 057E) or a known Switch-style pad (PowerA's 20D6:A711),
/// Xbox otherwise. Any other gamepad (an Xbox pad, or a virtual one such as XOutput's)
/// wins over a Switch pad, since that is the pad the game sees. Xbox on other platforms.
#[cfg(windows)]
pub fn pad_kind() -> PadKind {
    kind_of(&hid_gamepads())
}

#[cfg(not(windows))]
pub fn pad_kind() -> PadKind {
    PadKind::Xbox
}

/// Whether a Sony HID game controller is connected (the game's own auto-detection,
/// shared/input/ps_buttons.cpp).
pub fn sony_pad_connected() -> bool {
    pad_kind() == PadKind::PlayStation
}

/// Whether a Switch-style pad is connected (Nintendo vendor 057E, or a known third-party
/// Switch pad).
pub fn switch_pad_connected() -> bool {
    pad_kind() == PadKind::Switch
}

/// Returns a captured, verified automatic gameplay profile. Layout detection alone tells
/// us only which *prompts* to draw, not the raw button order a Windows driver delivers.
/// Unknown Switch-style pads deliberately receive no automatic remap; `Custom` remains
/// the explicit per-player fallback.
#[cfg(windows)]
pub fn switch_remap() -> Option<&'static str> {
    switch_remap_of(&hid_gamepads())
}

#[cfg(windows)]
fn switch_remap_of(pads: &[(u32, u32)]) -> Option<&'static str> {
    // An XOutput/Steam virtual Xbox pad has already normalized physical positions.
    if kind_of(pads) != PadKind::Switch {
        return None;
    }
    if pads
        .iter()
        .any(|&(vendor, product)| vendor == POWERA && product == POWERA_CORE_SWITCH)
    {
        return Some(POWERA_CORE_SWITCH_REMAP);
    }
    None
}

#[cfg(not(windows))]
pub fn switch_remap() -> Option<&'static str> {
    None
}

/// The game input (before pad_remap) that each browser gamepad button 0..3 gives for a raw
/// HID pad (Chromium's mapping ""), so the launcher's live picture goes through the same
/// translation as the game. The browser reports the Switch's raw order Y, B, A, X (left,
/// bottom, right, top); SDL hands them over positionally (bottom -> the game's A), so the
/// order is X, A, B, Y. The verified PowerA profile reports physical B/A/Y/X as the game's
/// X/A/Y/B, so its order is Y, X, A, B. With a virtual Xbox pad present (XOutput) the game
/// reads that pad's positional order.
#[cfg(windows)]
pub fn raw_face_inputs() -> [&'static str; 4] {
    let pads = hid_gamepads();
    if kind_of(&pads) == PadKind::Switch
        && pads
            .iter()
            .any(|&(vendor, product)| vendor == POWERA && product == POWERA_CORE_SWITCH)
    {
        ["Y", "X", "A", "B"]
    } else {
        ["X", "A", "B", "Y"]
    }
}

#[cfg(not(windows))]
pub fn raw_face_inputs() -> [&'static str; 4] {
    ["X", "A", "B", "Y"]
}

/// The Controller layout in effect: the stored one, or Auto when unset and no manual
/// remap is set, Custom when unset and pad_remap is set.
pub fn layout_view(stored: &str, remap: &str) -> &'static str {
    match stored {
        "auto" => "auto",
        "xbox" => "xbox",
        "switch" => "switch",
        "playstation" => "playstation",
        "custom" => "custom",
        _ => if remap.is_empty() { "auto" } else { "custom" },
    }
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;

    #[test]
    fn pad_kind_prefers_an_xbox_pad_over_a_switch_pad() {
        assert_eq!(kind_of(&[]), PadKind::Xbox);
        assert_eq!(kind_of(&[(0x20D6, 0xA711)]), PadKind::Switch);
        assert_eq!(kind_of(&[(0x057E, 0x2009)]), PadKind::Switch);
        assert_eq!(kind_of(&[(0x20D6, 0xA711), (0x045E, 0x028E)]), PadKind::Xbox);
        assert_eq!(kind_of(&[(0x045E, 0x028E), (0x20D6, 0xA711)]), PadKind::Xbox);
        assert_eq!(kind_of(&[(0x20D6, 0x2001)]), PadKind::Xbox);
        assert_eq!(kind_of(&[(0x054C, 0x09CC), (0x045E, 0x028E)]), PadKind::PlayStation);
        assert_eq!(kind_of(&[(0x045E, 0x028E), (0x054C, 0x09CC)]), PadKind::PlayStation);
    }

    #[test]
    fn only_verified_device_profiles_receive_an_automatic_remap() {
        let powera = Some(POWERA_CORE_SWITCH_REMAP);
        assert_eq!(switch_remap_of(&[]), None);
        assert_eq!(switch_remap_of(&[(0x045E, 0x02EA)]), None);
        assert_eq!(switch_remap_of(&[(0x054C, 0x09CC)]), None);
        assert_eq!(switch_remap_of(&[(0x20D6, 0xA711)]), powera);
        assert_eq!(switch_remap_of(&[(0x057E, 0x2009)]), None);
        assert_eq!(switch_remap_of(&[(0x20D6, 0xA711), (0x045E, 0x028E)]), None);
    }
}
