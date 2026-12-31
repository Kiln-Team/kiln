//! `kiln run` on a lab that runs already (kiln#478): its mods summary stands in kiln.log from before the command, so it is
//! read there and not waited for. And a stop that fails is told as one. With a stand-in for tools/lab/lab.sh.
#![cfg(unix)]
use std::io::Write;
use std::path::PathBuf;
use std::process::Command;
use std::sync::OnceLock;
use std::time::{Duration, Instant};

/// The stand-in checkout: `lab.sh pid` answers a pid for every lab, `lab.sh stop` fails for the lab `stuck`. Written once,
/// before any test starts a process (a script that is still open for writing somewhere cannot be run).
fn root() -> &'static PathBuf {
    static ROOT: OnceLock<PathBuf> = OnceLock::new();
    ROOT.get_or_init(|| {
        use std::os::unix::fs::PermissionsExt;
        let root = std::env::temp_dir().join(format!("kiln-cli-run-lab-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let tools = root.join("repo/tools/lab");
        std::fs::create_dir_all(&tools).unwrap();
        let sh = tools.join("lab.sh");
        std::fs::write(&sh, "#!/bin/sh\ncase \"$1\" in\n  pid) echo 4242 ;;\n  stop) [ \"$2\" != stuck ] ;;\n  *) exit 9 ;;\nesac\n").unwrap();
        std::fs::set_permissions(&sh, std::fs::Permissions::from_mode(0o755)).unwrap();
        root
    })
}

fn lab(name: &str, log: &str) -> PathBuf {
    let labs = root().join("labs");
    std::fs::create_dir_all(labs.join(format!("{name}.pfx"))).unwrap();
    let logs = labs.join(name).join("kiln/logs");
    std::fs::create_dir_all(&logs).unwrap();
    let file = logs.join("kiln.log");
    std::fs::write(&file, log).unwrap();
    file
}

fn kiln_run(name: &str, extra: &[&str]) -> (serde_json::Value, bool, Duration) {
    let t0 = Instant::now();
    let out = Command::new(env!("CARGO_BIN_EXE_kiln"))
        .env("KILN_DATA_DIR", root().join("data"))
        .env("KILN_LABS", root().join("labs"))
        .env("KILN_REPO", root().join("repo"))
        .args(["--json", "run", "--server", name])
        .args(extra)
        .output()
        .unwrap();
    let text = String::from_utf8_lossy(&out.stdout).into_owned();
    let answer = serde_json::from_str(&text).unwrap_or_else(|e| panic!("{e}: {text}\n{}", String::from_utf8_lossy(&out.stderr)));
    (answer, out.status.success(), t0.elapsed())
}

const BOOT: &str = "[I 12:00:00.000] [kiln] Kiln 0.2.0-dev.33.45 starting (pid 4)\n";
const SUMMARY: &str = "[W 12:00:01.000] [host] mods: 2 loaded, 1 failed, 0 skipped; load order: a, b\n";
const STARTED: &str = "[I 12:00:02.000] [host] lifecycle: server started (step 1, game-log)\n";

#[test]
fn a_lab_that_runs_already_answers_from_the_log_it_has() {
    // hours of later lines: more than one read of the log
    let mut log = format!("{BOOT}{SUMMARY}{STARTED}");
    while log.len() < 700_000 {
        log.push_str("[E 13:00:00.000] [mod:a] an error of the afternoon\n");
    }
    lab("runs", &log);
    let (out, ok, took) = kiln_run("runs", &["--wait", "6"]);
    assert!(ok, "{out}");
    assert_eq!(out["modsLoaded"], true, "{out}");
    let lines: Vec<&str> = out["lines"].as_array().unwrap().iter().map(|l| l.as_str().unwrap()).collect();
    assert_eq!(lines, [SUMMARY.trim_end(), STARTED.trim_end()], "the lines of the start and nothing after them");
    assert!(took < Duration::from_secs(5), "no wait: {took:?}");
}

#[test]
fn a_lab_that_is_still_loading_is_waited_for() {
    let file = lab("loads", &format!("{BOOT}{SUMMARY}"));
    let later = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(1200));
        std::fs::OpenOptions::new().append(true).open(file).unwrap().write_all(STARTED.as_bytes()).unwrap();
    });
    let (out, ok, _) = kiln_run("loads", &["--wait", "20"]);
    later.join().unwrap();
    assert!(ok, "{out}");
    assert_eq!(out["modsLoaded"], true, "{out}");
}

#[test]
fn a_running_lab_without_a_summary_still_ends_at_the_timeout() {
    lab("none", BOOT);
    let (out, ok, _) = kiln_run("none", &["--wait", "1"]);
    assert!(!ok, "{out}");
    assert_eq!(out["modsLoaded"], false, "{out}");
}

#[test]
fn a_stop_that_fails_is_no_success() {
    lab("stuck", BOOT);
    for how in ["--stop", "--restart"] {
        let (out, ok, _) = kiln_run("stuck", &[how, "--wait", "1"]);
        assert!(!ok, "{how}: {out}");
        assert_eq!(out["error"]["code"], "stop_failed", "{how}: {out}");
    }
}
