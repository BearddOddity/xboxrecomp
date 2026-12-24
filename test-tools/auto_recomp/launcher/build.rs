// Bakes one game into the launcher: auto_recomp sets AR_GAME_JSON to the
// game.json it wrote after locking the game's recomp.env, so each game gets
// its own launcher exe. Without it (a plain `cargo build`, the tests) a demo
// game is baked in.
use std::{env, fs, path::PathBuf};

fn main() {
    println!("cargo:rerun-if-env-changed=AR_GAME_JSON");
    let out = PathBuf::from(env::var("OUT_DIR").unwrap()).join("game.json");
    match env::var("AR_GAME_JSON") {
        Ok(path) if !path.is_empty() => {
            println!("cargo:rerun-if-changed={path}");
            fs::copy(&path, &out).unwrap_or_else(|e| panic!("AR_GAME_JSON {path}: {e}"));
        }
        _ => {
            fs::write(
                &out,
                r#"{"name": "Demo Game", "slug": "demo-game", "exe": "demo-game.exe",
                    "verdict": "running", "goal": "title",
                    "recomp_env": "RECOMP_FB_WINDOW=1\n"}"#,
            )
            .unwrap();
        }
    }
}
