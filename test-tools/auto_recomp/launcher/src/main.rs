// The game's launcher: play, this PC's settings, and a rebuild of the game
// from the player's own XBE with the switches auto_recomp locked. One exe per
// game: auto_recomp compiles it with that game baked in (build.rs).
#![cfg_attr(windows, windows_subsystem = "windows")]

use eframe::egui;
use recomp_launcher::*;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Mutex};

#[derive(PartialEq, Clone, Copy)]
enum Tab {
    Play,
    Settings,
    Learn,
    Rebuild,
    About,
}

struct App {
    pkg: Pkg,
    tab: Tab,
    game_dir: String,
    game_note: Result<Option<String>, String>,
    settings: Vec<String>,
    saved_note: String,
    playing: Option<Child>,
    play_note: String,
    cfg: Cfg,
    job: Option<(Job, Child, PathBuf)>,
    job_log: Arc<Mutex<Vec<String>>>,
    job_note: String,
    new_build: Option<PathBuf>,
}

fn package_dir() -> PathBuf {
    std::env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf))
        .unwrap_or_else(|| PathBuf::from("."))
}

impl App {
    fn new() -> Self {
        let pkg = Pkg::new(package_dir(), baked());
        let game_dir = pkg.game_dir().map(|p| p.display().to_string()).unwrap_or_default();
        let host = pkg.read_host();
        let settings = SETTINGS.iter().map(|(k, _, _)| env_value(&host, k)).collect();
        let cfg = pkg.load_cfg();
        let mut app = App {
            pkg, tab: Tab::Play, game_dir, game_note: Ok(None), settings,
            saved_note: String::new(), playing: None, play_note: String::new(), cfg,
            job: None, job_log: Arc::new(Mutex::new(Vec::new())), job_note: String::new(),
            new_build: None,
        };
        app.check_game();
        app
    }

    fn check_game(&mut self) {
        self.game_note = if self.game_dir.trim().is_empty() {
            Err("Pick the folder with your own copy of the game (it holds default.xbe).".into())
        } else {
            check_game_dir(Path::new(self.game_dir.trim()), &self.pkg.game)
        };
    }

    fn game_path(&self) -> Option<PathBuf> {
        self.game_note.is_ok().then(|| PathBuf::from(self.game_dir.trim()))
    }

    fn poll(&mut self) {
        if let Some(c) = &mut self.playing {
            if let Ok(Some(st)) = c.try_wait() {
                self.play_note = match st.code() {
                    Some(0) => "The game closed.".into(),
                    Some(n) => format!("The game stopped with code {n}. play.log has what it printed."),
                    None => "The game was stopped.".into(),
                };
                self.playing = None;
            }
        }
        if let Some((job, c, work)) = &mut self.job {
            if let Ok(Some(st)) = c.try_wait() {
                if matches!(*job, Job::Learn | Job::LearnDone) {
                    let done = *job == Job::LearnDone;
                    self.job = None;
                    self.play_note = match (st.code(), done) {
                        (Some(0), true) => "Marked as played through. The report is on the Learn tab.".into(),
                        (Some(0), false) => "Session done and learned from. Play again any time.".into(),
                        (Some(130), _) | (None, _) => "Learning stopped. What it found so far is kept.".into(),
                        (Some(n), _) => format!("Learning stopped with code {n}: see the Learn tab's log."),
                    };
                    self.job_note = self.play_note.clone();
                    return;
                }
                let work = work.clone();
                let what = if *job == Job::Rebuild { "Rebuild" } else { "Probe" };
                self.new_build = self.pkg.new_build(&work);
                self.job_note = match (st.code(), &self.new_build) {
                    (Some(0), Some(_)) => format!("{what} done: the new build reached its goal."),
                    (_, Some(_)) => format!("{what} done, but the new build did not reach its goal \
                                             (code {}). See the log above.", st.code().unwrap_or(-1)),
                    _ => format!("{what} failed (code {}). See the log above.", st.code().unwrap_or(-1)),
                };
                self.job = None;
            }
        }
    }

    fn start_job(&mut self, job: Job) {
        let Some(game) = self.game_path() else {
            self.job_note = "Pick your game folder on the Play tab first.".into();
            return;
        };
        let _ = self.pkg.save_cfg(&self.cfg);
        let work = match self.pkg.prepare_work(&self.cfg) {
            Ok(w) => w,
            Err(e) => {
                self.job_note = format!("Could not set up {}: {e}", self.cfg.work_dir);
                return;
            }
        };
        let py = python();
        let (prog, args) = self.pkg.job_cmd(job, &self.cfg, &work, &game, &py);
        let mut c = Command::new(&prog);
        c.args(&args).current_dir(&work).stdout(Stdio::piped()).stderr(Stdio::piped())
            .env("PYTHONUNBUFFERED", "1");
        no_window(&mut c);
        match c.spawn() {
            Ok(mut child) => {
                let log = self.job_log.clone();
                log.lock().unwrap().clear();
                log.lock().unwrap().push(format!("$ {prog} {}", args.join(" ")));
                for pipe in [child.stdout.take().map(|p| Box::new(p) as Box<dyn std::io::Read + Send>),
                             child.stderr.take().map(|p| Box::new(p) as Box<dyn std::io::Read + Send>)]
                    .into_iter().flatten() {
                    let log = log.clone();
                    std::thread::spawn(move || {
                        for line in BufReader::new(pipe).lines().map_while(Result::ok) {
                            let mut l = log.lock().unwrap();
                            l.push(line);
                            if l.len() > 5000 {
                                l.drain(..1000);
                            }
                        }
                    });
                }
                self.job_note = match job {
                    Job::Rebuild => "Rebuilding: lift, compile, then a test run. Usually 30-90 minutes.".into(),
                    Job::Reprobe => "Finding the switches again: every probe, several hours.".into(),
                    Job::Learn => "Playing and learning. If the game freezes, press It's stuck. \
                                   Close the game window when you are done; then it learns from \
                                   the session (replays can take a while).".into(),
                    Job::LearnDone => "Writing the final report.".into(),
                };
                if job == Job::Learn {
                    self.play_note = self.job_note.clone();
                }
                self.new_build = None;
                self.job = Some((job, child, work));
            }
            Err(e) => {
                self.job_note = format!("Could not start Python ({prog}): {e}. This needs Python 3 \
                                         (a rebuild also Git, CMake and Visual Studio).");
                self.play_note = self.job_note.clone();
            }
        }
    }

    fn play_tab(&mut self, ui: &mut egui::Ui) {
        ui.label("Your game folder (your own copy, holds default.xbe):");
        ui.horizontal(|ui| {
            let r = ui.add(egui::TextEdit::singleline(&mut self.game_dir).desired_width(420.0));
            if r.lost_focus() {
                self.check_game();
            }
            if ui.button("Browse…").clicked() {
                if let Some(d) = rfd::FileDialog::new().pick_folder() {
                    self.game_dir = d.display().to_string();
                    self.check_game();
                }
            }
        });
        match &self.game_note {
            Err(e) => { ui.colored_label(egui::Color32::from_rgb(220, 120, 60), e); }
            Ok(Some(w)) => { ui.colored_label(egui::Color32::from_rgb(220, 180, 60), w); }
            Ok(None) => { ui.colored_label(egui::Color32::from_rgb(155, 212, 42), "Game found."); }
        }
        ui.add_space(8.0);
        let learning = matches!(self.job, Some((Job::Learn, _, _)));
        if ui.add_enabled(self.job.is_none(), egui::Checkbox::new(&mut self.cfg.learn,
            "Learn while I play: record each session; after a freeze or crash, find the switch \
             that gets past it")).changed() {
            let _ = self.pkg.save_cfg(&self.cfg);
        }
        ui.add_space(8.0);
        let can = self.game_path().is_some() && self.playing.is_none() && self.job.is_none()
            && self.pkg.exe().is_file();
        ui.horizontal(|ui| {
            if ui.add_enabled(can, egui::Button::new(egui::RichText::new("Play").size(22.0)).min_size(egui::vec2(160.0, 44.0))).clicked() {
                if self.cfg.learn {
                    if let Some(g) = self.game_path() {
                        let _ = self.pkg.save_game_dir(&g);
                    }
                    self.start_job(Job::Learn);
                } else {
                    self.play_now();
                }
            }
            if learning {
                if ui.button("It's stuck").on_hover_text("Stops the game; the session counts as frozen where its frames stopped").clicked() {
                    self.play_note = match self.pkg.say_stuck() {
                        Ok(()) => "Stopping the game: it learns from the freeze next.".into(),
                        Err(e) => format!("Could not tell it: {e}"),
                    };
                }
                if ui.button("Stop learning").clicked() {
                    if let Some((_, c, _)) = &mut self.job {
                        kill_tree(c);
                    }
                    self.job = None;
                    self.play_note = "Learning stopped. What it found so far is kept.".into();
                }
            }
        });
        if !self.pkg.exe().is_file() {
            ui.label(format!("{} is missing: rebuild it on the Rebuild tab.", self.pkg.game.exe));
        }
        ui.label(&self.play_note);
        ui.add_space(8.0);
        ui.horizontal(|ui| {
            if ui.button("Open play.log").clicked() {
                open(&self.pkg.play_log());
            }
            if ui.button("Open the game's folder").clicked() {
                open(&self.pkg.dir);
            }
        });
    }

    fn play_now(&mut self) {
        if let Some(g) = self.game_path() {
                let _ = self.pkg.save_game_dir(&g);
                match self.pkg.play(Some(&g)) {
                    Ok(c) => {
                        self.playing = Some(c);
                        self.play_note = "Running.".into();
                    }
                    Err(e) => self.play_note = format!("Could not start {}: {e}", self.pkg.game.exe),
                }
        }
    }

    fn learn_tab(&mut self, ui: &mut egui::Ui) {
        ui.label("Learn while you play: each session is recorded (your pad, the game's log). When \
                  the game freezes or crashes, your session is replayed with switches on until one \
                  gets past that spot, or one is tried in your next session. What works is locked \
                  into recomp.env. Functions the game called that the lift missed are added and \
                  the game rebuilt. Your saves are copied first; replays never touch them.");
        ui.add_space(8.0);
        match self.pkg.learn_state() {
            None => {
                ui.label("No session yet. Tick \"Learn while I play\" on the Play tab and play.");
            }
            Some(st) => {
                let rows = [
                    ("Sessions", format!("{} ({:.0} min played){}", st.sessions, st.minutes,
                                         if st.finished { ", played through" } else { "" })),
                    ("Files the game opened", st.files.to_string()),
                    ("Functions added", st.seeds.to_string()),
                    ("Switches locked", if st.locked.is_empty() { "none yet".into() } else { st.locked.join(", ") }),
                    ("Next session tries", st.trial.clone().unwrap_or_else(|| "nothing".into())),
                    ("Spots still stopping it", if st.open.is_empty() { "none".into() } else { st.open.join("; ") }),
                    ("Spots it got past", if st.fixed.is_empty() { "none yet".into() } else { st.fixed.join("; ") }),
                ];
                egui::Grid::new("learn").num_columns(2).spacing([16.0, 6.0]).show(ui, |ui| {
                    for (k, v) in rows {
                        ui.label(k);
                        ui.add(egui::Label::new(v).wrap());
                        ui.end_row();
                    }
                });
            }
        }
        ui.add_space(8.0);
        let busy = self.job.is_some();
        ui.horizontal(|ui| {
            if ui.button("Open the learn report").clicked() {
                open(&self.pkg.learn_report());
            }
            if ui.add_enabled(!busy && self.pkg.learn_state().is_some(),
                              egui::Button::new("I finished the game")).clicked() {
                self.start_job(Job::LearnDone);
            }
            if ui.add_enabled(matches!(self.job, Some((Job::Learn, _, _))), egui::Button::new("Stop learning")).clicked() {
                if let Some((_, c, _)) = &mut self.job {
                    kill_tree(c);
                }
                self.job = None;
                self.job_note = "Learning stopped. What it found so far is kept.".into();
            }
        });
        ui.label(&self.job_note);
        ui.add_space(6.0);
        let lines = self.job_log.lock().unwrap().clone();
        egui::ScrollArea::vertical().stick_to_bottom(true).auto_shrink([false, false]).show(ui, |ui| {
            ui.add(egui::Label::new(egui::RichText::new(lines.join("\n")).monospace().size(11.0)).wrap());
        });
    }

    fn settings_tab(&mut self, ui: &mut egui::Ui) {
        ui.label("This PC's settings (host.env). They win over the game's recomp.env.");
        ui.add_space(6.0);
        egui::Grid::new("settings").num_columns(2).spacing([16.0, 8.0]).show(ui, |ui| {
            for (i, (_, label, choices)) in SETTINGS.iter().enumerate() {
                ui.label(*label);
                let cur = self.settings[i].clone();
                let shown = choices.iter().find(|(v, _)| *v == cur).map(|(_, l)| l.to_string())
                    .unwrap_or_else(|| format!("{cur} (set by hand)"));
                egui::ComboBox::from_id_salt(i).selected_text(shown).width(360.0).show_ui(ui, |ui| {
                    for (v, l) in choices.iter() {
                        ui.selectable_value(&mut self.settings[i], v.to_string(), *l);
                    }
                });
                ui.end_row();
            }
        });
        ui.add_space(10.0);
        ui.horizontal(|ui| {
            if ui.button("Save").clicked() {
                let mut text = self.pkg.read_host();
                for (i, (k, _, _)) in SETTINGS.iter().enumerate() {
                    text = set_env(&text, k, Some(&self.settings[i]));
                }
                self.saved_note = match std::fs::write(self.pkg.host_env(), text) {
                    Ok(()) => "Saved. The next Play uses them.".into(),
                    Err(e) => format!("Could not write host.env: {e}"),
                };
            }
            if ui.button("Open host.env").clicked() {
                open(&self.pkg.host_env());
            }
        });
        ui.label(&self.saved_note);
        ui.add_space(14.0);
        ui.separator();
        ui.label("The game's own switches (recomp.env) were found by the probe.");
        if ui.button("Put back the locked recomp.env").clicked() {
            self.saved_note = match self.pkg.restore_env() {
                Ok(()) => "recomp.env is as auto_recomp locked it.".into(),
                Err(e) => format!("Could not write recomp.env: {e}"),
            };
        }
    }

    fn rebuild_tab(&mut self, ui: &mut egui::Ui) {
        ui.label("Rebuild this game from your own default.xbe with the locked switches, \
                  or run every probe again. Needs Python 3, Git, CMake and Visual Studio 2022.");
        ui.add_space(6.0);
        let busy = self.job.is_some();
        for (label, value) in [("SDK folder", &mut self.cfg.sdk_dir), ("Work folder", &mut self.cfg.work_dir)] {
            ui.horizontal(|ui| {
                ui.add_sized([90.0, 20.0], egui::Label::new(label));
                ui.add_enabled(!busy, egui::TextEdit::singleline(value).desired_width(440.0));
                if ui.add_enabled(!busy, egui::Button::new("Browse…")).clicked() {
                    if let Some(d) = rfd::FileDialog::new().pick_folder() {
                        *value = d.display().to_string();
                    }
                }
            });
        }
        if !self.pkg.game.sdk_url.is_empty() {
            ui.small(format!("An empty SDK folder gets the SDK from {} at {}.",
                             self.pkg.game.sdk_url, self.pkg.game.sdk_commit));
        }
        ui.add_space(6.0);
        ui.horizontal(|ui| {
            if ui.add_enabled(!busy, egui::Button::new("Rebuild from my XBE")).clicked() {
                self.start_job(Job::Rebuild);
            }
            if ui.add_enabled(!busy, egui::Button::new("Find the switches again (hours)")).clicked() {
                self.start_job(Job::Reprobe);
            }
            if ui.add_enabled(busy, egui::Button::new("Stop")).clicked() {
                if let Some((_, c, _)) = &mut self.job {
                    kill_tree(c);
                }
                self.job = None;
                self.job_note = "Stopped. Start it again to go on from where it was.".into();
            }
        });
        ui.label(&self.job_note);
        if let Some(nb) = self.new_build.clone() {
            if ui.button("Use the new build").clicked() {
                self.job_note = match self.pkg.install_build(&nb) {
                    Ok(f) => format!("Installed: {}. The old exe is kept as .bak.", f.join(", ")),
                    Err(e) => format!("Could not install: {e}"),
                };
                self.new_build = None;
            }
        }
        ui.add_space(6.0);
        let lines = self.job_log.lock().unwrap().clone();
        egui::ScrollArea::vertical().stick_to_bottom(true).auto_shrink([false, false]).show(ui, |ui| {
            ui.add(egui::Label::new(egui::RichText::new(lines.join("\n")).monospace().size(11.0)).wrap());
        });
    }

    fn about_tab(&mut self, ui: &mut egui::Ui) {
        let g = &self.pkg.game;
        egui::Grid::new("about").num_columns(2).spacing([16.0, 6.0]).show(ui, |ui| {
            for (k, v) in [("Game", g.name.as_str()), ("Probe result", g.verdict.as_str()),
                           ("Goal", g.goal.as_str()), ("Made", g.made.as_str()),
                           ("SDK", g.sdk_commit.as_str()), ("Exe", g.exe.as_str())] {
                ui.label(k);
                ui.label(v);
                ui.end_row();
            }
        });
        ui.add_space(8.0);
        ui.label("Switches in recomp.env now:");
        let env = std::fs::read_to_string(self.pkg.recomp_env()).unwrap_or_default();
        for (k, v) in parse_env(&env) {
            ui.monospace(format!("  {k}={v}"));
        }
        ui.add_space(8.0);
        if ui.button("Open the auto_recomp report").clicked() {
            open(&self.pkg.report());
        }
        ui.add_space(8.0);
        ui.label("This folder holds no game files. Share it only without them.");
    }
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        self.poll();
        if self.job.is_some() || self.playing.is_some() {
            ui.ctx().request_repaint_after(std::time::Duration::from_millis(250));
        }
        egui::Panel::top("head").show(ui, |ui| {
            ui.add_space(6.0);
            ui.heading(&self.pkg.game.name);
            ui.horizontal(|ui| {
                for (t, name) in [(Tab::Play, "Play"), (Tab::Settings, "Settings"),
                                  (Tab::Learn, "Learn"), (Tab::Rebuild, "Rebuild"), (Tab::About, "About")] {
                    ui.selectable_value(&mut self.tab, t, name);
                }
            });
            ui.add_space(4.0);
        });
        egui::CentralPanel::default().show(ui, |ui| match self.tab {
            Tab::Play => self.play_tab(ui),
            Tab::Settings => self.settings_tab(ui),
            Tab::Learn => self.learn_tab(ui),
            Tab::Rebuild => self.rebuild_tab(ui),
            Tab::About => self.about_tab(ui),
        });
    }
}

fn main() -> eframe::Result {
    let app = App::new();
    let title = format!("{} Launcher", app.pkg.game.name);
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size([720.0, 520.0]).with_title(&title),
        ..Default::default()
    };
    eframe::run_native(&title, options, Box::new(|cc| {
        let mut v = egui::Visuals::dark();
        let green = egui::Color32::from_rgb(0x9b, 0xd4, 0x2a);
        v.selection.bg_fill = egui::Color32::from_rgb(0x4a, 0x6b, 0x12);
        v.selection.stroke.color = green;
        v.hyperlink_color = green;
        cc.egui_ctx.set_visuals(v);
        Ok(Box::new(app))
    }))
}
