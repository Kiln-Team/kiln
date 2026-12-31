//! Run a lock-sensitive scenario on its own thread, including its thread-local provider and fixture setup.
//! A second blocking acquisition of quick.lock must fail the test instead of wedging the test binary.
pub fn run(scenario: impl FnOnce() + Send + 'static) {
    use std::sync::mpsc;
    let (done, result) = mpsc::channel();
    let worker = std::thread::spawn(move || {
        scenario();
        let _ = done.send(());
    });
    if let Err(mpsc::RecvTimeoutError::Timeout) = result.recv_timeout(std::time::Duration::from_secs(30)) {
        panic!("pack or mod update did not finish within 30 seconds, check for a nested quick lock");
    }
    if let Err(e) = worker.join() {
        std::panic::resume_unwind(e);
    }
}
