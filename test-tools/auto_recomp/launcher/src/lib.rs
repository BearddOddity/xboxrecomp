//! The launcher's logic, kept apart from the window so it can be tested:
//! the game baked in at build time, host.env and play.cfg, starting the game,
//! and the rebuild (auto_recomp --rebuild) it runs from the game's own XBE.
//!
//! Test tool, made by auto_recomp. No AI anywhere in it.

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs;
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};

/// What auto_recomp knew about the game when it compiled this launcher.
#[derive(Clone, Debug, Default, Serialize, Deserialize, PartialEq)]
#[serde(default)]
pub struct Game {
    pub name: String,
    pub slug: String,
    /// the recompiled exe, beside the launcher
    pub exe: String,
    /// default.xbe the switches were found with
    pub xbe_sha256: String,
    pub sdk_url: String,
    pub sdk_commit: String,
    pub verdict: String,
    pub goal: String,
    pub made: String,
    /// recomp.env as locked, to put back after an edit
    pub recomp_env: String,
    pub switches: BTreeMap<String, String>,
}

pub const BAKED: &str = include_str!(concat!(env!("OUT_DIR"), "/game.json"));

pub fn baked() -> Game {
    serde_json::from_str(BAKED).unwrap_or_default()
}

// ------------------------------------------------------------------ env files

fn valid_key(k: &str) -> bool {
    let mut c = k.chars();
    matches!(c.next(), Some(ch) if ch.is_ascii_alphabetic() || ch == '_')
        && c.all(|ch| ch.is_ascii_alphanumeric() || ch == '_')
}

/// The KEY=VALUE lines that are on (not commented, value not empty), as the
/// runtime's recomp_env.c reads them: quotes around a value are dropped.
pub fn parse_env(text: &str) -> Vec<(String, String)> {
    let mut out = Vec::new();
    for line in text.lines() {
        let t = line.trim();
        if t.is_empty() || t.starts_with('#') {
            continue;
        }
        let Some((k, v)) = t.split_once('=') else { continue };
        let (k, mut v) = (k.trim(), v.trim());
        if v.len() >= 2 && v.starts_with('"') && v.ends_with('"') {
            v = &v[1..v.len() - 1];
        }
        if valid_key(k) && !v.is_empty() {
            out.push((k.to_string(), v.to_string()));
        }
    }
    out
}

pub fn env_value(text: &str, key: &str) -> String {
    parse_env(text).into_iter().rev().find(|(k, _)| k == key).map(|(_, v)| v).unwrap_or_default()
}

/// text with KEY set to value (None or "": off, the line commented out).
/// An on line is changed in place; else a commented `# KEY=` line is turned
/// on; else a line is added. Comments and the file's line ends are kept.
pub fn set_env(text: &str, key: &str, value: Option<&str>) -> String {
    let nl = if text.contains("\r\n") { "\r\n" } else { "\n" };
    let value = value.filter(|v| !v.is_empty());
    let is_on = |l: &str| {
        let t = l.trim();
        !t.starts_with('#') && t.split_once('=').map(|(k, _)| k.trim() == key).unwrap_or(false)
    };
    let is_off = |l: &str| {
        let t = l.trim();
        t.starts_with('#')
            && t.trim_start_matches('#').trim().split_once('=').map(|(k, _)| k.trim() == key)
                .unwrap_or(false)
    };
    let mut lines: Vec<String> = text.lines().map(str::to_string).collect();
    let mut done = false;
    let mut i = 0;
    while i < lines.len() {
        if is_on(&lines[i]) {
            if done {
                lines.remove(i);
                continue;
            }
            lines[i] = match value {
                Some(v) => format!("{key}={v}"),
                None => format!("# {}", lines[i].trim()),
            };
            done = true;
        }
        i += 1;
    }
    if !done {
        if let Some(v) = value {
            match lines.iter().position(|l| is_off(l)) {
                Some(j) => lines[j] = format!("{key}={v}"),
                None => lines.push(format!("{key}={v}")),
            }
        }
    }
    let mut s = lines.join(nl);
    s.push_str(nl);
    s
}

/// Settings a player may change, written to host.env: (switch, label,
/// [(value, label)]). "" is off: the game's recomp.env, or the runtime's
/// default, decides. A host.env line wins over recomp.env.
pub const SETTINGS: &[(&str, &str, &[(&str, &str)])] = &[
    ("RECOMP_HID", "Controller", &[
        ("", "XInput pads only"),
        ("auto", "Auto: XInput and other pads (Steam Controller 2026, ...)"),
        ("auto,generic", "Auto, plus any USB gamepad"),
        ("generic", "Any USB gamepad"),
        ("triton", "Steam Controller 2026 only"),
        ("all", "Every profile"),
    ]),
    ("RECOMP_FULLSCREEN", "Screen", &[("", "Window"), ("1", "Fullscreen")]),
    ("RECOMP_WINDOW_SCALE", "Window size", &[
        ("", "Default (2x)"), ("1", "1x"), ("2", "2x"), ("3", "3x"), ("4", "4x"),
    ]),
    ("RECOMP_SKIP_MOVIES", "Movies", &[
        ("", "As the game's recomp.env says"),
        ("hold", "Play them; hold A for 1 s to skip one"),
    ]),
    ("RECOMP_AUDIO_BUF_COUNT", "Audio buffers (crackle: more)", &[
        ("", "Default"), ("4", "4"), ("6", "6"), ("8", "8"),
    ]),
    ("RECOMP_AUDIO_BUF_SAMPLES", "Audio buffer size", &[
        ("", "Default"), ("512", "512"), ("1024", "1024"), ("2048", "2048"),
    ]),
];

// ------------------------------------------------------------------ the package

pub struct Pkg {
    pub dir: PathBuf,
    pub game: Game,
}

/// Where the launcher keeps its own choices (SDK and work folders).
#[derive(Clone, Debug, Default, Serialize, Deserialize, PartialEq)]
#[serde(default)]
pub struct Cfg {
    pub sdk_dir: String,
    pub work_dir: String,
    /// Play runs auto_recomp --learn: each session is recorded and watched
    pub learn: bool,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Job {
    /// lift and build from the player's XBE with the locked switches
    Rebuild,
    /// run every probe again (hours)
    Reprobe,
    /// play one session through auto_recomp --learn, then learn from it
    Learn,
    /// the player is through the game: the final report
    LearnDone,
}

/// What learn/learn.json says, for the Learn tab.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct LearnState {
    pub sessions: usize,
    pub minutes: f64,
    pub files: usize,
    pub seeds: u64,
    pub locked: Vec<String>,
    pub trial: Option<String>,
    pub open: Vec<String>,
    pub fixed: Vec<String>,
    pub finished: bool,
}

impl LearnState {
    pub fn from_json(text: &str) -> Option<LearnState> {
        let v: serde_json::Value = serde_json::from_str(text).ok()?;
        let arr = |k: &str| v.get(k).and_then(|x| x.as_array()).cloned().unwrap_or_default();
        let mut st = LearnState {
            sessions: arr("sessions").len(),
            minutes: arr("sessions").iter()
                .filter_map(|s| s.get("secs").and_then(|x| x.as_f64())).sum::<f64>() / 60.0,
            files: v.get("files").and_then(|x| x.as_object()).map(|o| o.len()).unwrap_or(0),
            seeds: v.get("seeds").and_then(|x| x.as_u64()).unwrap_or(0),
            finished: v.get("finished").and_then(|x| x.as_bool()).unwrap_or(false),
            ..Default::default()
        };
        for lk in arr("locked") {
            for s in lk.get("switches").and_then(|x| x.as_array()).cloned().unwrap_or_default() {
                if let Some(s) = s.as_str() {
                    st.locked.push(s.to_string());
                }
            }
        }
        if let Some(t) = v.get("trial").filter(|t| !t.is_null()) {
            st.trial = Some(format!("{} (for {})", t.get("item").and_then(|x| x.as_str()).unwrap_or("?"),
                                    t.get("spot").and_then(|x| x.as_str()).unwrap_or("?")));
        }
        if let Some(fs) = v.get("failures").and_then(|x| x.as_object()) {
            for (spot, f) in fs {
                match f.get("fixed_by").and_then(|x| x.as_array()) {
                    Some(by) if !by.is_empty() => st.fixed.push(format!(
                        "{spot}: {}", by.iter().filter_map(|x| x.as_str()).collect::<Vec<_>>().join(", "))),
                    _ => st.open.push(spot.clone()),
                }
            }
        }
        Some(st)
    }
}

impl Pkg {
    pub fn new(dir: impl Into<PathBuf>, game: Game) -> Self {
        Pkg { dir: dir.into(), game }
    }
    pub fn exe(&self) -> PathBuf { self.dir.join(&self.game.exe) }
    pub fn host_env(&self) -> PathBuf { self.dir.join("host.env") }
    pub fn recomp_env(&self) -> PathBuf { self.dir.join("recomp.env") }
    pub fn play_cfg(&self) -> PathBuf { self.dir.join("play.cfg") }
    pub fn play_log(&self) -> PathBuf { self.dir.join("play.log") }
    pub fn recipe(&self) -> PathBuf { self.dir.join("rebuild").join("recipe") }
    pub fn tool(&self) -> PathBuf { self.dir.join("rebuild").join("auto_recomp.py") }
    pub fn report(&self) -> PathBuf { self.recipe().join("auto_recomp").join("report.md") }
    pub fn learn_dir(&self) -> PathBuf { self.dir.join("learn") }
    pub fn learn_report(&self) -> PathBuf { self.learn_dir().join("report.md") }
    /// Tells a learn session the game is stuck: it is stopped and counted
    /// as frozen where its frames stopped.
    pub fn stuck_file(&self) -> PathBuf { self.learn_dir().join("stuck") }

    pub fn learn_state(&self) -> Option<LearnState> {
        LearnState::from_json(&fs::read_to_string(self.learn_dir().join("learn.json")).ok()?)
    }

    pub fn say_stuck(&self) -> io::Result<()> {
        fs::create_dir_all(self.learn_dir())?;
        fs::write(self.stuck_file(), "")
    }
    fn cfg_path(&self) -> PathBuf { self.dir.join("launcher.json") }

    pub fn load_cfg(&self) -> Cfg {
        let mut c: Cfg = fs::read_to_string(self.cfg_path())
            .ok().and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
        if c.sdk_dir.is_empty() {
            c.sdk_dir = self.dir.join("rebuild").join("sdk").display().to_string();
        }
        if c.work_dir.is_empty() {
            c.work_dir = self.dir.join("rebuild").join("work").display().to_string();
        }
        c
    }

    pub fn save_cfg(&self, c: &Cfg) -> io::Result<()> {
        fs::write(self.cfg_path(), serde_json::to_string_pretty(c).unwrap())
    }

    /// The game folder: game\ beside the exe, else play.cfg's (play.bat
    /// writes and reads the same file).
    pub fn game_dir(&self) -> Option<PathBuf> {
        let beside = self.dir.join("game");
        if beside.join("default.xbe").is_file() {
            return Some(beside);
        }
        let s = fs::read_to_string(self.play_cfg()).ok()?;
        let p = PathBuf::from(s.lines().next()?.trim().trim_matches('"'));
        p.join("default.xbe").is_file().then_some(p)
    }

    pub fn save_game_dir(&self, dir: &Path) -> io::Result<()> {
        fs::write(self.play_cfg(), format!("{}\r\n", dir.display()))
    }

    pub fn read_host(&self) -> String { fs::read_to_string(self.host_env()).unwrap_or_default() }

    /// Put the recomp.env auto_recomp locked back beside the exe.
    pub fn restore_env(&self) -> io::Result<()> {
        fs::write(self.recomp_env(), &self.game.recomp_env)
    }

    /// The environment the game starts with: the launcher's, minus any
    /// RECOMP_* (only the files decide), plus host.env and the game folder.
    pub fn play_env(&self, parent: impl IntoIterator<Item = (String, String)>, game_dir: Option<&Path>)
        -> Vec<(String, String)> {
        let mut env: Vec<(String, String)> = parent.into_iter()
            .filter(|(k, _)| !k.to_ascii_uppercase().starts_with("RECOMP_")).collect();
        env.extend(parse_env(&self.read_host()));
        if let Some(g) = game_dir {
            if g != self.dir.join("game") {
                env.push(("RECOMP_GAME_DIR".into(), g.display().to_string()));
            }
        }
        env
    }

    /// Start the game; what it prints goes to play.log.
    pub fn play(&self, game_dir: Option<&Path>) -> io::Result<Child> {
        let log = fs::File::create(self.play_log())?;
        Command::new(self.exe())
            .current_dir(&self.dir)
            .env_clear()
            .envs(self.play_env(std::env::vars(), game_dir))
            .stdout(Stdio::from(log.try_clone()?))
            .stderr(Stdio::from(log))
            .spawn()
    }

    /// The work project for a rebuild: the recipe copied in once, and the
    /// package's recomp.env (as the player has it now) over its own.
    pub fn prepare_work(&self, cfg: &Cfg) -> io::Result<PathBuf> {
        let work = PathBuf::from(&cfg.work_dir).join(&self.game.slug);
        if !work.join("CMakeLists.txt").is_file() {
            copy_dir(&self.recipe(), &work)?;
        }
        if self.recomp_env().is_file() {
            fs::copy(self.recomp_env(), work.join("recomp.env"))?;
        }
        Ok(work)
    }

    /// The auto_recomp command for a job: (program, arguments).
    pub fn job_cmd(&self, job: Job, cfg: &Cfg, work: &Path, game_dir: &Path, python: &[String])
        -> (String, Vec<String>) {
        let mut args: Vec<String> = python[1..].to_vec();
        args.push(self.tool().display().to_string());
        for (k, v) in [("--project", work.display().to_string()),
                       ("--game-dir", game_dir.display().to_string()),
                       ("--sdk", cfg.sdk_dir.clone())] {
            args.push(k.into());
            args.push(v);
        }
        if !self.game.sdk_url.is_empty() {
            args.extend(["--sdk-url".into(), self.game.sdk_url.clone()]);
        }
        if !self.game.sdk_commit.is_empty() {
            args.extend(["--sdk-ref".into(), self.game.sdk_commit.clone()]);
        }
        let pkg = self.dir.display().to_string();
        match job {
            Job::Rebuild => args.extend(["--rebuild", "--no-zip", "--look-secs", "60"].map(String::from)),
            Job::Reprobe => args.extend(["--restart", "--no-zip"].map(String::from)),
            Job::Learn => args.extend(["--learn".to_string(), "--package".into(), pkg]),
            Job::LearnDone => args.extend(["--learn-done".to_string(), "--package".into(), pkg]),
        }
        (python[0].clone(), args)
    }

    /// The exe a job made: <work>/dist/<slug>/, when it is there.
    pub fn new_build(&self, work: &Path) -> Option<PathBuf> {
        let d = work.join("dist").join(&self.game.slug);
        d.join(&self.game.exe).is_file().then_some(d)
    }

    /// Copy a new build's exe, .pdb, .dll files and recomp.env over the
    /// package's (the old exe kept as <exe>.bak). The names copied.
    pub fn install_build(&self, from: &Path) -> io::Result<Vec<String>> {
        let exe = self.exe();
        if exe.is_file() {
            fs::copy(&exe, exe.with_extension("exe.bak"))?;
        }
        let mut done = Vec::new();
        for e in fs::read_dir(from)? {
            let p = e?.path();
            let name = p.file_name().unwrap().to_string_lossy().to_string();
            let ext = p.extension().map(|x| x.to_string_lossy().to_ascii_lowercase()).unwrap_or_default();
            if p.is_file() && (name == self.game.exe || name == "recomp.env"
                               || ext == "pdb" || ext == "dll") {
                fs::copy(&p, self.dir.join(&name))?;
                done.push(name);
            }
        }
        done.sort();
        Ok(done)
    }
}

pub fn copy_dir(src: &Path, dst: &Path) -> io::Result<()> {
    fs::create_dir_all(dst)?;
    for e in fs::read_dir(src)? {
        let e = e?;
        let to = dst.join(e.file_name());
        if e.file_type()?.is_dir() {
            copy_dir(&e.path(), &to)?;
        } else {
            fs::copy(e.path(), to)?;
        }
    }
    Ok(())
}

pub fn sha256_file(path: &Path) -> io::Result<String> {
    let mut f = fs::File::open(path)?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    Ok(h.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

/// What to tell the player about a game folder they picked.
pub fn check_game_dir(dir: &Path, game: &Game) -> Result<Option<String>, String> {
    let xbe = dir.join("default.xbe");
    if !xbe.is_file() {
        return Err(format!("No default.xbe in {}", dir.display()));
    }
    if game.xbe_sha256.is_empty() {
        return Ok(None);
    }
    match sha256_file(&xbe) {
        Ok(h) if h.eq_ignore_ascii_case(&game.xbe_sha256) => Ok(None),
        Ok(_) => Ok(Some("This default.xbe is not the one the switches were found with \
                          (another version or region?). Rebuild from it on the Rebuild tab."
                          .into())),
        Err(e) => Err(format!("Cannot read {}: {e}", xbe.display())),
    }
}

/// The Python that runs auto_recomp: ["py", "-3"] on Windows when the
/// launcher is there, else python / python3.
pub fn python() -> Vec<String> {
    let works = |cmd: &[&str]| {
        let mut c = Command::new(cmd[0]);
        c.args(&cmd[1..]).arg("--version").stdout(Stdio::null()).stderr(Stdio::null());
        no_window(&mut c);
        c.status().map(|s| s.success()).unwrap_or(false)
    };
    for cand in [&["py", "-3"][..], &["python3"][..], &["python"][..]] {
        if works(cand) {
            return cand.iter().map(|s| s.to_string()).collect();
        }
    }
    vec!["python".into()]
}

/// No console window for a child of the (windowed) launcher.
pub fn no_window(c: &mut Command) {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        c.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
    }
    #[cfg(not(windows))]
    let _ = c;
}

/// End a child and everything it started (cmake, the compiler, the game).
/// Windows: taskkill /T takes the whole tree. Elsewhere auto_recomp gets a
/// SIGTERM first, which it takes as Ctrl+C: it ends the game and builds it
/// started (each in its own process group) before it goes.
pub fn kill_tree(child: &mut Child) {
    #[cfg(windows)]
    {
        let mut c = Command::new("taskkill");
        c.args(["/PID", &child.id().to_string(), "/T", "/F"]).stdout(Stdio::null()).stderr(Stdio::null());
        no_window(&mut c);
        let _ = c.status();
    }
    #[cfg(not(windows))]
    {
        let term = Command::new("kill").args(["-TERM", &child.id().to_string()])
            .stdout(Stdio::null()).stderr(Stdio::null()).status();
        if term.map(|s| s.success()).unwrap_or(false) {
            for _ in 0..100 {
                if let Ok(Some(_)) = child.try_wait() {
                    return;
                }
                std::thread::sleep(std::time::Duration::from_millis(50));
            }
        }
    }
    let _ = child.kill();
    let _ = child.wait();
}

/// Open a file or folder with what the system uses for it.
pub fn open(path: &Path) {
    #[cfg(windows)]
    let mut c = {
        let mut c = Command::new("explorer");
        c.arg(path);
        c
    };
    #[cfg(not(windows))]
    let mut c = {
        let mut c = Command::new("xdg-open");
        c.arg(path);
        c
    };
    let _ = c.spawn();
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("launcher-test-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    fn game() -> Game {
        Game { name: "Some Game".into(), slug: "some-game".into(), exe: "some-game.exe".into(),
               sdk_url: "https://example.invalid/sdk.git".into(), sdk_commit: "abc123".into(),
               recomp_env: "RECOMP_PB_EXEC=1\n".into(), ..Default::default() }
    }

    #[test]
    fn baked_game_parses() {
        let g = baked();
        assert!(!g.name.is_empty() && !g.exe.is_empty());
    }

    #[test]
    fn parse_env_reads_what_the_runtime_reads() {
        let t = "# c\nRECOMP_A=1\n  RECOMP_B = \"x y\" \n# RECOMP_C=1\nRECOMP_D=\nbad line\n9X=1\n";
        assert_eq!(parse_env(t), vec![("RECOMP_A".into(), "1".into()), ("RECOMP_B".into(), "x y".into())]);
        assert_eq!(env_value(t, "RECOMP_B"), "x y");
        assert_eq!(env_value(t, "RECOMP_C"), "");
    }

    #[test]
    fn set_env_changes_turns_on_turns_off_and_adds() {
        let t = "# head\r\nRECOMP_HID=auto\r\n# RECOMP_AUDIO_BUF_COUNT=8\r\n";
        let a = set_env(t, "RECOMP_HID", Some("triton"));
        assert_eq!(a, "# head\r\nRECOMP_HID=triton\r\n# RECOMP_AUDIO_BUF_COUNT=8\r\n");
        let b = set_env(&a, "RECOMP_AUDIO_BUF_COUNT", Some("6"));
        assert!(b.contains("\r\nRECOMP_AUDIO_BUF_COUNT=6\r\n") && !b.contains("# RECOMP_AUDIO"));
        let c = set_env(&b, "RECOMP_HID", None);
        assert!(c.contains("# RECOMP_HID=triton") && env_value(&c, "RECOMP_HID").is_empty());
        let d = set_env(&c, "RECOMP_FULLSCREEN", Some("1"));
        assert!(d.ends_with("RECOMP_FULLSCREEN=1\r\n"));
        assert_eq!(set_env("RECOMP_X=1\nRECOMP_X=2\n", "RECOMP_X", Some("3")), "RECOMP_X=3\n");
        assert_eq!(set_env("", "RECOMP_X", Some("")), "\n");
    }

    #[test]
    fn game_dir_beside_wins_then_play_cfg() {
        let d = tmp("gamedir");
        let p = Pkg::new(&d, game());
        assert_eq!(p.game_dir(), None);
        let mine = d.join("my copy");
        fs::create_dir_all(&mine).unwrap();
        p.save_game_dir(&mine).unwrap();
        assert_eq!(p.game_dir(), None);                       // no xbe there yet
        fs::write(mine.join("default.xbe"), b"x").unwrap();
        assert_eq!(p.game_dir(), Some(mine.clone()));
        fs::create_dir_all(d.join("game")).unwrap();
        fs::write(d.join("game").join("default.xbe"), b"x").unwrap();
        assert_eq!(p.game_dir(), Some(d.join("game")));
    }

    #[test]
    fn play_env_drops_shell_switches_and_adds_host_env_and_game_dir() {
        let d = tmp("playenv");
        let p = Pkg::new(&d, game());
        fs::write(p.host_env(), "RECOMP_HID=auto\n# RECOMP_FULLSCREEN=1\n").unwrap();
        let env = p.play_env(vec![("PATH".into(), "x".into()), ("RECOMP_PB_EXEC".into(), "0".into())],
                             Some(Path::new("/games/g")));
        assert!(env.contains(&("PATH".into(), "x".into())));
        assert!(env.contains(&("RECOMP_HID".into(), "auto".into())));
        assert!(env.contains(&("RECOMP_GAME_DIR".into(), "/games/g".into())));
        assert!(!env.iter().any(|(k, _)| k == "RECOMP_PB_EXEC" || k == "RECOMP_FULLSCREEN"));
        let beside = p.play_env(vec![], Some(&d.join("game")));
        assert!(!beside.iter().any(|(k, _)| k == "RECOMP_GAME_DIR"));
    }

    #[test]
    fn job_cmd_builds_the_auto_recomp_command() {
        let p = Pkg::new("/pkg", game());
        let cfg = Cfg { sdk_dir: "/sdk".into(), work_dir: "/work".into(), learn: false };
        let py: Vec<String> = vec!["py".into(), "-3".into()];
        let (prog, a) = p.job_cmd(Job::Rebuild, &cfg, Path::new("/work/some-game"), Path::new("/g"), &py);
        assert_eq!(prog, "py");
        assert_eq!(a[0], "-3");
        assert!(a[1].ends_with("auto_recomp.py"));
        let s = a.join(" ");
        for want in ["--project /work/some-game", "--game-dir /g", "--sdk /sdk",
                     "--sdk-url https://example.invalid/sdk.git", "--sdk-ref abc123", "--rebuild"] {
            assert!(s.contains(want), "{want} in {s}");
        }
        let (_, b) = p.job_cmd(Job::Reprobe, &cfg, Path::new("/w"), Path::new("/g"), &py);
        assert!(b.contains(&"--restart".to_string()) && !b.contains(&"--rebuild".to_string()));
    }

    #[test]
    fn job_cmd_learn_plays_the_package() {
        let p = Pkg::new("/pkg", game());
        let cfg = Cfg { sdk_dir: "/sdk".into(), work_dir: "/work".into(), learn: true };
        let py: Vec<String> = vec!["python3".into()];
        let (prog, a) = p.job_cmd(Job::Learn, &cfg, Path::new("/work/some-game"), Path::new("/g"), &py);
        assert_eq!(prog, "python3");
        let s = a.join(" ");
        for want in ["--learn --package /pkg", "--game-dir /g", "--project /work/some-game", "--sdk /sdk"] {
            assert!(s.contains(want), "{want} in {s}");
        }
        let (_, b) = p.job_cmd(Job::LearnDone, &cfg, Path::new("/w"), Path::new("/g"), &py);
        assert!(b.join(" ").contains("--learn-done --package /pkg"));
    }

    #[cfg(not(windows))]
    #[test]
    fn kill_tree_asks_politely_first() {
        // a shell that, told to stop, leaves a mark first
        let d = tmp("kill");
        let mark = d.join("stopped");
        let script = format!("trap 'echo bye > {}; exit 0' TERM; while :; do sleep 0.05; done",
                             mark.display());
        let mut c = Command::new("sh").args(["-c", &script]).spawn().unwrap();
        std::thread::sleep(std::time::Duration::from_millis(300));
        kill_tree(&mut c);
        assert!(mark.is_file());
    }

    #[test]
    fn learn_state_reads_learn_json() {
        let j = r#"{"sessions": [{"secs": 600}, {"secs": 1200}], "files": {"a": 1, "b": 2, "c": 2},
                   "seeds": 3, "locked": [{"switches": ["RECOMP_PVIDEO=1"]}],
                   "trial": {"item": "RECOMP_VBLANK=paced", "spot": "froze after d:\\x"},
                   "failures": {"froze after d:\\a": {"fixed_by": ["RECOMP_PVIDEO=1"]},
                                "crash after boot": {"fixed_by": null}},
                   "finished": false}"#;
        let st = LearnState::from_json(j).unwrap();
        assert_eq!((st.sessions, st.files, st.seeds), (2, 3, 3));
        assert!((st.minutes - 30.0).abs() < 0.01);
        assert_eq!(st.locked, vec!["RECOMP_PVIDEO=1"]);
        assert_eq!(st.trial.as_deref(), Some("RECOMP_VBLANK=paced (for froze after d:\\x)"));
        assert_eq!(st.open, vec!["crash after boot"]);
        assert_eq!(st.fixed, vec!["froze after d:\\a: RECOMP_PVIDEO=1"]);
        assert!(LearnState::from_json("nope").is_none());
        let d = tmp("learn");
        let p = Pkg::new(&d, game());
        assert!(p.learn_state().is_none());
        p.say_stuck().unwrap();
        assert!(p.stuck_file().is_file());
    }

    #[test]
    fn cfg_defaults_and_round_trip() {
        let d = tmp("cfg");
        let p = Pkg::new(&d, game());
        let c = p.load_cfg();
        assert!(c.sdk_dir.ends_with("sdk") && c.work_dir.ends_with("work"));
        let c2 = Cfg { sdk_dir: "/s".into(), work_dir: "/w".into(), learn: true };
        p.save_cfg(&c2).unwrap();
        assert_eq!(p.load_cfg(), c2);
    }

    #[test]
    fn prepare_work_copies_the_recipe_once_and_the_current_recomp_env() {
        let d = tmp("work");
        let p = Pkg::new(&d, game());
        fs::create_dir_all(p.recipe().join("src")).unwrap();
        fs::write(p.recipe().join("CMakeLists.txt"), "x").unwrap();
        fs::write(p.recipe().join("src").join("main.c"), "x").unwrap();
        fs::write(p.recipe().join("recomp.env"), "OLD=1\n").unwrap();
        fs::write(p.recomp_env(), "RECOMP_NEW=1\n").unwrap();
        let cfg = Cfg { sdk_dir: "/s".into(), work_dir: d.join("w").display().to_string(), learn: false };
        let w = p.prepare_work(&cfg).unwrap();
        assert!(w.join("src").join("main.c").is_file());
        assert_eq!(fs::read_to_string(w.join("recomp.env")).unwrap(), "RECOMP_NEW=1\n");
        fs::write(w.join("src").join("main.c"), "edited").unwrap();
        p.prepare_work(&cfg).unwrap();                          // not copied again
        assert_eq!(fs::read_to_string(w.join("src").join("main.c")).unwrap(), "edited");
    }

    #[test]
    fn install_build_copies_the_new_exe_and_keeps_the_old() {
        let d = tmp("install");
        let p = Pkg::new(&d, game());
        fs::write(p.exe(), "old").unwrap();
        let w = d.join("w");
        assert_eq!(p.new_build(&w), None);
        let nb = w.join("dist").join("some-game");
        fs::create_dir_all(&nb).unwrap();
        for (f, t) in [("some-game.exe", "new"), ("some-game.pdb", "p"), ("x.dll", "d"),
                       ("recomp.env", "RECOMP_A=1\n"), ("play.bat", "b"), ("host.env", "h")] {
            fs::write(nb.join(f), t).unwrap();
        }
        assert_eq!(p.new_build(&w), Some(nb.clone()));
        let done = p.install_build(&nb).unwrap();
        assert_eq!(done, vec!["recomp.env", "some-game.exe", "some-game.pdb", "x.dll"]);
        assert_eq!(fs::read_to_string(p.exe()).unwrap(), "new");
        assert_eq!(fs::read_to_string(d.join("some-game.exe.bak")).unwrap(), "old");
        assert!(!d.join("host.env").exists());                 // the player's own stay
    }

    #[test]
    fn restore_env_puts_back_the_locked_file() {
        let d = tmp("restore");
        let p = Pkg::new(&d, game());
        fs::write(p.recomp_env(), "edited\n").unwrap();
        p.restore_env().unwrap();
        assert_eq!(fs::read_to_string(p.recomp_env()).unwrap(), "RECOMP_PB_EXEC=1\n");
    }

    #[test]
    fn check_game_dir_tells_a_missing_or_other_xbe() {
        let d = tmp("check");
        let mut g = game();
        assert!(check_game_dir(&d, &g).is_err());
        fs::write(d.join("default.xbe"), b"abc").unwrap();
        assert_eq!(check_game_dir(&d, &g), Ok(None));
        g.xbe_sha256 = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD".into();
        assert_eq!(check_game_dir(&d, &g), Ok(None));          // sha256("abc"), any case
        g.xbe_sha256 = "00".into();
        assert!(check_game_dir(&d, &g).unwrap().unwrap().contains("not the one"));
    }

    #[test]
    fn every_setting_has_an_off_choice_first() {
        for (k, _, choices) in SETTINGS {
            assert!(k.starts_with("RECOMP_") && choices[0].0.is_empty(), "{k}");
        }
    }
}
