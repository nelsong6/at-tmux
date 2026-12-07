//! `ordos install`'s Windows registrations: the tasks through Task Scheduler, the Claude
//! plugin junctions, and the Start menu shortcut with its taskbar pin (install.rs).

use std::path::{Path, PathBuf};
use std::process::Command;

use serde_json::Value;

use super::{ours, task_xml, taskbar_layout, Place, LAYOUT_FILE};

fn schtasks(args: &[&str]) -> Result<String, String> {
    let out = Command::new("schtasks")
        .args(args)
        .output()
        .map_err(|e| format!("schtasks: {e}"))?;
    if out.status.success() {
        Ok(String::from_utf8_lossy(&out.stdout).into_owned())
    } else {
        Err(String::from_utf8_lossy(&out.stderr).trim().to_string())
    }
}

/// The account a task runs as, DOMAIN\name: the user this runs as (at-update's run is his).
fn user() -> String {
    format!(
        "{}\\{}",
        std::env::var("USERDOMAIN").unwrap_or_default(),
        std::env::var("USERNAME").unwrap_or_default()
    )
}

/// Registers every task the components declare, each a role of ordos.exe through `current`,
/// and removes those an earlier install registered that this build no longer declares (their
/// Source is ordos). A task run as the PC's agents' account (SES-314) is registered only on a
/// PC that names one, as at-update did; no PC names one today, and on one that does this
/// install fails rather than skip it.
pub fn tasks(place: &Place, decl: &Value) -> Result<Vec<String>, Vec<String>> {
    let user = user();
    let agents = std::env::var("AT_AGENT_ACCOUNT").unwrap_or_default();
    let current = place.current();
    let mut lines = Vec::new();
    let mut errs = Vec::new();
    let mut declared = Vec::new();
    let dir = std::env::temp_dir().join(format!("ordos-install-{}", std::process::id()));
    let _ = std::fs::create_dir_all(&dir);
    for task in decl.as_array().into_iter().flatten() {
        let name = task["name"].as_str().unwrap_or_default().to_string();
        if task["account"].as_str() == Some("agent") {
            if agents.is_empty() {
                // A PC naming no agents' account runs no task as one.
                continue;
            }
            errs.push(format!(
                "{name} runs as the agents' account {agents}, whose password ordos install doesn't register tasks with yet (at-update did; ORD-57)"
            ));
            declared.push(name);
            continue;
        }
        if task["logon"].as_str() == Some("password") {
            errs.push(format!(
                "{name} runs with the PC's sign-in password, which ordos install doesn't register tasks with yet (ORD-57)"
            ));
            declared.push(name);
            continue;
        }
        let xml = task_xml(task, &user, &current, "");
        if xml.contains("{uid}") {
            errs.push(format!(
                "{name} names {{uid}}, which only an agents' task takes"
            ));
            continue;
        }
        declared.push(name.clone());
        let file = dir.join(format!("{}.xml", declared.len()));
        let mut bytes = vec![0xff, 0xfe];
        for u in xml.encode_utf16() {
            bytes.extend_from_slice(&u.to_le_bytes());
        }
        if let Err(e) = std::fs::write(&file, &bytes) {
            errs.push(format!("{name}: {e}"));
            continue;
        }
        let path = file.display().to_string();
        match schtasks(&["/create", "/tn", &name, "/xml", &path, "/f"]) {
            Ok(_) => lines.push(format!("registered {name}")),
            Err(e) => errs.push(format!("{name}: {e}")),
        }
    }
    let _ = std::fs::remove_dir_all(&dir);
    match schtasks(&["/query", "/xml", "ONE"]) {
        Err(e) => errs.push(format!("reading the registered tasks: {e}")),
        Ok(all) => {
            for gone in ours(&all) {
                if declared.iter().any(|d| d.eq_ignore_ascii_case(&gone)) {
                    continue;
                }
                let _ = schtasks(&["/end", "/tn", &gone]);
                match schtasks(&["/delete", "/tn", &gone, "/f"]) {
                    Ok(_) => lines.push(format!("removed {gone}: this build declares it no more")),
                    Err(e) => errs.push(format!("removing {gone}: {e}")),
                }
            }
        }
    }
    if errs.is_empty() {
        Ok(lines)
    } else {
        Err(errs)
    }
}

/// A path as a junction or a person names it, for comparing: without Windows' `\\?\` or
/// `\??\` prefix and a trailing separator, in lower case.
fn plain(p: &Path) -> String {
    let s = p.display().to_string();
    let s = s
        .strip_prefix(r"\\?\")
        .or_else(|| s.strip_prefix(r"\??\"))
        .unwrap_or(&s);
    s.trim_end_matches('\\').to_lowercase()
}

/// Whether `link` is a junction (or symbolic link) and where it leads.
fn junction_target(link: &Path) -> Option<PathBuf> {
    let meta = std::fs::symlink_metadata(link).ok()?;
    if !meta.file_type().is_symlink() && !is_reparse_point(&meta) {
        return None;
    }
    std::fs::read_link(link).ok()
}

fn is_reparse_point(meta: &std::fs::Metadata) -> bool {
    use std::os::windows::fs::MetadataExt;
    const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x400;
    meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT != 0
}

/// Each component's Claude plugin folder, a junction `<root>\claude-plugins\<name>` to it
/// through current (the folder home-sync's CLAUDE_CODE_PLUGIN_DIRS lists), as at-update kept
/// them; a junction into the world's folder this build no longer declares goes, and one
/// another app holds is left and said.
pub fn plugins(place: &Place, decl: &Value) -> Result<Vec<String>, Vec<String>> {
    let plugin_root = place.root.join("claude-plugins");
    let ours_prefix = plain(&place.root.join("ordos")) + "\\";
    let mut lines = Vec::new();
    let mut errs = Vec::new();
    let declared: Vec<(String, PathBuf)> = decl
        .as_object()
        .into_iter()
        .flatten()
        .map(|(name, rel)| {
            (
                name.clone(),
                place.current().join(rel.as_str().unwrap_or_default()),
            )
        })
        .collect();
    if !declared.is_empty() {
        if let Err(e) = std::fs::create_dir_all(&plugin_root) {
            return Err(vec![format!("{}: {e}", plugin_root.display())]);
        }
    }
    for (name, target) in &declared {
        let link = plugin_root.join(name);
        match junction_target(&link) {
            Some(have) if plain(&have) == plain(target) => continue,
            Some(have) if !plain(&have).starts_with(&ours_prefix) => {
                errs.push(format!(
                    "{} leads to {}, another app's: it waits for that app to give it up",
                    link.display(),
                    have.display()
                ));
                continue;
            }
            Some(_) => {
                if let Err(e) = std::fs::remove_dir(&link) {
                    errs.push(format!("{}: {e}", link.display()));
                    continue;
                }
            }
            None if link.exists() => {
                errs.push(format!("{} is a folder, not a junction", link.display()));
                continue;
            }
            None => {}
        }
        let made = Command::new("cmd")
            .args(["/d", "/c", "mklink", "/J"])
            .arg(&link)
            .arg(target)
            .output();
        match made {
            Ok(o) if o.status.success() => {
                lines.push(format!("{} -> {}", link.display(), target.display()))
            }
            Ok(o) => errs.push(format!(
                "{}: {}",
                link.display(),
                String::from_utf8_lossy(&o.stderr).trim()
            )),
            Err(e) => errs.push(format!("{}: {e}", link.display())),
        }
    }
    for entry in std::fs::read_dir(&plugin_root)
        .into_iter()
        .flatten()
        .flatten()
    {
        let name = entry.file_name().to_string_lossy().into_owned();
        if declared.iter().any(|(d, _)| d.eq_ignore_ascii_case(&name)) {
            continue;
        }
        let Some(have) = junction_target(&entry.path()) else {
            continue;
        };
        if plain(&have).starts_with(&ours_prefix) {
            match std::fs::remove_dir(entry.path()) {
                Ok(()) => lines.push(format!("removed {name}: this build declares it no more")),
                Err(e) => errs.push(format!("{}: {e}", entry.path().display())),
            }
        }
    }
    if errs.is_empty() {
        Ok(lines)
    } else {
        Err(errs)
    }
}

/// The world's Start menu shortcut for every user, `%ProgramData%\...\Programs\ordos.lnk`, to
/// ordos.exe through current with the AppUserModelID its window has (the old at-terminal's,
/// so the taskbar pin holds), its icon this release's own ordos.exe, written when any of the
/// three differs; and with `taskbar`, the world's own
/// Start layout pinning it, named by Explorer's StartLayoutFile and LockedStartLayout
/// policies, as at-update wrote its own before.
pub fn shortcut(place: &Place, decl: &Value) -> Result<Vec<String>, Vec<String>> {
    if decl.is_null() {
        return Ok(Vec::new());
    }
    let data = PathBuf::from(std::env::var("ProgramData").unwrap_or(r"C:\ProgramData".into()));
    let link = data.join(r"Microsoft\Windows\Start Menu\Programs\ordos.lnk");
    let target = place
        .current()
        .join(decl["program"].as_str().unwrap_or("ordos.exe"));
    let app_id = decl["appID"].as_str().unwrap_or_default();
    // The icon is named in the release's own folder, not through current: the shell keeps a
    // shortcut's icon by the path it names, so one through current would keep showing an
    // earlier release's (the snake, after the Ix, ORD-59). Each release names its own, so its
    // install rewrites the shortcut and Start reads the icon again.
    let icon = place
        .folder
        .join(decl["program"].as_str().unwrap_or("ordos.exe"));
    let mut lines = Vec::new();
    let mut errs = Vec::new();
    let same = shell::read(&link).is_ok_and(|(t, id, i)| {
        plain(Path::new(&t)) == plain(&target)
            && id == app_id
            && plain(Path::new(&i)) == plain(&icon)
    });
    if !same {
        match shell::write(&link, &target, app_id, &icon) {
            Ok(()) => lines.push(format!("wrote {}", link.display())),
            Err(e) => errs.push(format!("{}: {e}", link.display())),
        }
    }
    if decl["taskbar"].as_bool() == Some(true) {
        let layout = data.join(LAYOUT_FILE);
        let want = taskbar_layout(&link.display().to_string());
        if std::fs::read_to_string(&layout).ok().as_deref() != Some(want.as_str()) {
            let written = layout
                .parent()
                .map_or(Ok(()), std::fs::create_dir_all)
                .and_then(|()| std::fs::write(&layout, &want));
            match written {
                Ok(()) => lines.push(format!("wrote the taskbar layout {}", layout.display())),
                Err(e) => errs.push(format!("{}: {e}", layout.display())),
            }
        }
        match policy::pin(&layout.display().to_string()) {
            Ok(true) => lines.push("set Explorer's Start layout policy to the world's".into()),
            Ok(false) => {}
            Err(e) => errs.push(format!("Explorer's Start layout policy: {e}")),
        }
    }
    if errs.is_empty() {
        Ok(lines)
    } else {
        Err(errs)
    }
}

/// A shortcut through IShellLinkW and its property store, the only way to its AppUserModelID.
mod shell {
    use std::path::Path;

    use windows::core::{Interface, HSTRING, PWSTR};
    use windows::Win32::Storage::EnhancedStorage::PKEY_AppUserModel_ID;
    use windows::Win32::System::Com::StructuredStorage::{PropVariantClear, PROPVARIANT};
    use windows::Win32::System::Com::{
        CoCreateInstance, CoInitializeEx, IPersistFile, CLSCTX_INPROC_SERVER,
        COINIT_APARTMENTTHREADED, STGM_READ,
    };
    use windows::Win32::System::Variant::VT_LPWSTR;
    use windows::Win32::UI::Shell::PropertiesSystem::IPropertyStore;
    use windows::Win32::UI::Shell::{IShellLinkW, ShellLink};

    fn link() -> Result<IShellLinkW, String> {
        unsafe {
            let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
            CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER).map_err(|e| e.to_string())
        }
    }

    /// The shortcut's target, as stored, its AppUserModelID, and the file its icon is read from
    /// (empty for none: the target's own).
    pub fn read(path: &Path) -> Result<(String, String, String), String> {
        if !path.exists() {
            return Err("missing".into());
        }
        unsafe {
            let link = link()?;
            let file: IPersistFile = link.cast().map_err(|e| e.to_string())?;
            file.Load(&HSTRING::from(path), STGM_READ)
                .map_err(|e| e.to_string())?;
            let mut buf = vec![0u16; 32768];
            // SLGP_RAWPATH: the path as stored, not resolved through a missing folder.
            link.GetPath(&mut buf, std::ptr::null_mut(), 4)
                .map_err(|e| e.to_string())?;
            let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
            let target = String::from_utf16_lossy(&buf[..end]);
            let mut index = 0;
            buf.fill(0);
            link.GetIconLocation(&mut buf, &mut index)
                .map_err(|e| e.to_string())?;
            let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
            let icon = String::from_utf16_lossy(&buf[..end]);
            let store: IPropertyStore = link.cast().map_err(|e| e.to_string())?;
            let mut v = store
                .GetValue(&PKEY_AppUserModel_ID)
                .map_err(|e| e.to_string())?;
            let inner = &v.Anonymous.Anonymous;
            let id = if inner.vt == VT_LPWSTR && !inner.Anonymous.pwszVal.is_null() {
                inner.Anonymous.pwszVal.to_string().unwrap_or_default()
            } else {
                String::new()
            };
            let _ = PropVariantClear(&mut v);
            Ok((target, id, icon))
        }
    }

    /// Writes the shortcut to target with the AppUserModelID app_id, its icon icon's first.
    pub fn write(path: &Path, target: &Path, app_id: &str, icon: &Path) -> Result<(), String> {
        unsafe {
            let link = link()?;
            link.SetPath(&HSTRING::from(target))
                .map_err(|e| e.to_string())?;
            link.SetIconLocation(&HSTRING::from(icon), 0)
                .map_err(|e| e.to_string())?;
            if let Some(dir) = target.parent() {
                link.SetWorkingDirectory(&HSTRING::from(dir))
                    .map_err(|e| e.to_string())?;
            }
            let store: IPropertyStore = link.cast().map_err(|e| e.to_string())?;
            let mut wide: Vec<u16> = app_id.encode_utf16().chain([0]).collect();
            let mut v = PROPVARIANT::default();
            (*v.Anonymous.Anonymous).vt = VT_LPWSTR;
            (*v.Anonymous.Anonymous).Anonymous.pwszVal = PWSTR(wide.as_mut_ptr());
            // The store copies the value; the string stays ours, so v is never cleared.
            store
                .SetValue(&PKEY_AppUserModel_ID, &v)
                .map_err(|e| e.to_string())?;
            store.Commit().map_err(|e| e.to_string())?;
            std::mem::forget(v);
            let file: IPersistFile = link.cast().map_err(|e| e.to_string())?;
            if let Some(dir) = path.parent() {
                std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
            }
            file.Save(&HSTRING::from(path), true)
                .map_err(|e| e.to_string())
        }
    }
}

/// Explorer's Start layout policy (HKLM\SOFTWARE\Policies\Microsoft\Windows\Explorer).
mod policy {
    use windows::core::HSTRING;
    use windows::Win32::System::Registry::{
        RegGetValueW, RegSetKeyValueW, HKEY_LOCAL_MACHINE, REG_DWORD, REG_EXPAND_SZ, RRF_NOEXPAND,
        RRF_RT_REG_DWORD, RRF_RT_REG_EXPAND_SZ, RRF_RT_REG_SZ,
    };

    const KEY: &str = r"SOFTWARE\Policies\Microsoft\Windows\Explorer";

    fn text(name: &str) -> Option<String> {
        let mut buf = vec![0u16; 1024];
        let mut size = (buf.len() * 2) as u32;
        let r = unsafe {
            RegGetValueW(
                HKEY_LOCAL_MACHINE,
                &HSTRING::from(KEY),
                &HSTRING::from(name),
                RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                None,
                Some(buf.as_mut_ptr().cast()),
                Some(&mut size),
            )
        };
        if r.is_err() {
            return None;
        }
        let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
        Some(String::from_utf16_lossy(&buf[..end]))
    }

    fn dword(name: &str) -> Option<u32> {
        let mut v = 0u32;
        let mut size = 4u32;
        let r = unsafe {
            RegGetValueW(
                HKEY_LOCAL_MACHINE,
                &HSTRING::from(KEY),
                &HSTRING::from(name),
                RRF_RT_REG_DWORD,
                None,
                Some((&mut v as *mut u32).cast()),
                Some(&mut size),
            )
        };
        r.is_ok().then_some(v)
    }

    /// Names layout as the Start layout and locks it; true when it changed anything.
    pub fn pin(layout: &str) -> Result<bool, String> {
        let mut changed = false;
        if !text("StartLayoutFile").is_some_and(|h| h.eq_ignore_ascii_case(layout)) {
            let wide: Vec<u16> = layout.encode_utf16().chain([0]).collect();
            unsafe {
                RegSetKeyValueW(
                    HKEY_LOCAL_MACHINE,
                    &HSTRING::from(KEY),
                    &HSTRING::from("StartLayoutFile"),
                    REG_EXPAND_SZ.0,
                    Some(wide.as_ptr().cast()),
                    (wide.len() * 2) as u32,
                )
            }
            .ok()
            .map_err(|e| e.to_string())?;
            changed = true;
        }
        if dword("LockedStartLayout") != Some(1) {
            let one = 1u32;
            unsafe {
                RegSetKeyValueW(
                    HKEY_LOCAL_MACHINE,
                    &HSTRING::from(KEY),
                    &HSTRING::from("LockedStartLayout"),
                    REG_DWORD.0,
                    Some((&one as *const u32).cast()),
                    4,
                )
            }
            .ok()
            .map_err(|e| e.to_string())?;
            changed = true;
        }
        Ok(changed)
    }
}

#[cfg(test)]
mod tests {
    use super::shell;

    /// A shortcut written here reads back with its target, AppUserModelID and icon, the three
    /// `shortcut` compares to decide whether to write it again.
    #[test]
    fn a_shortcut_reads_back_its_target_id_and_icon() {
        let dir = std::env::temp_dir().join(format!("ordos-install-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let link = dir.join("ordos.lnk");
        let target = dir.join(r"ordos\current\ordos.exe");
        let icon = dir.join(r"ordos\v0.1.11\ordos.exe");
        shell::write(&link, &target, "at-home.at-terminal", &icon).expect("writing the shortcut");
        let (t, id, i) = shell::read(&link).expect("reading the shortcut");
        let _ = std::fs::remove_dir_all(&dir);
        assert_eq!(t, target.display().to_string());
        assert_eq!(id, "at-home.at-terminal");
        assert_eq!(i, icon.display().to_string());
    }
}
