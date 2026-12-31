//! One request for one question, and a newer question in a lane ends the older wait.

use crate::crucible::catalog::flights::{Flights, Landed};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::mpsc::{Receiver, channel};
use std::time::Duration;

fn flights() -> &'static Flights<u32> {
    Box::leak(Box::default())
}

/// A question whose answer comes when the test sends it.
fn held(f: &'static Flights<u32>, lane: Option<&'static str>, key: &'static str, started: &'static AtomicUsize)
    -> (std::sync::mpsc::Sender<u32>, Receiver<Landed<u32>>) {
    let (go, wait) = channel::<u32>();
    let (done, landed) = channel();
    std::thread::spawn(move || {
        let answer = f.ask(lane, key, move || {
            started.fetch_add(1, Ordering::SeqCst);
            wait.recv_timeout(Duration::from_secs(20)).unwrap_or_default()
        });
        done.send(answer).unwrap();
    });
    (go, landed)
}

fn until(what: impl Fn() -> bool) {
    for _ in 0..2000 {
        if what() {
            return;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    panic!("it never came to that");
}

fn get(r: &Receiver<Landed<u32>>) -> Landed<u32> {
    r.recv_timeout(Duration::from_secs(20)).unwrap()
}

#[test]
fn two_pages_with_one_question_make_one_request() {
    static STARTED: AtomicUsize = AtomicUsize::new(0);
    let f = flights();
    let (go, first) = held(f, None, "a", &STARTED);
    until(|| STARTED.load(Ordering::SeqCst) == 1);
    let (_go2, second) = held(f, None, "a", &STARTED);
    // the second waits, without a request of its own, while another question goes its way
    assert_eq!(f.ask(None, "b", || 7), Landed::Answer(7));
    assert!(second.recv_timeout(Duration::from_millis(100)).is_err());
    go.send(1).unwrap();
    assert_eq!((get(&first), get(&second)), (Landed::Answer(1), Landed::Answer(1)));
    assert_eq!(STARTED.load(Ordering::SeqCst), 1);
    // answered: the next one asks again
    assert_eq!(f.ask(None, "a", || 2), Landed::Answer(2));
}

#[test]
fn a_newer_search_ends_the_older_wait_and_no_other() {
    static STARTED: AtomicUsize = AtomicUsize::new(0);
    let f = flights();
    let (old_go, old) = held(f, Some("list"), "lam", &STARTED);
    let (page_go, page) = held(f, None, "page", &STARTED);
    let (counts_go, counts) = held(f, Some("counts"), "lam-counts", &STARTED);
    until(|| STARTED.load(Ordering::SeqCst) == 3);
    let (new_go, new) = held(f, Some("list"), "lamp", &STARTED);
    assert_eq!(get(&old), Landed::Canceled);
    until(|| STARTED.load(Ordering::SeqCst) == 4); // on a busy machine the next one would cancel it before it has asked
    // the older request still runs: going back to it waits for that one
    let (_none, again) = held(f, Some("list"), "lam", &STARTED);
    assert_eq!(get(&new), Landed::Canceled);
    old_go.send(1).unwrap();
    assert_eq!(get(&again), Landed::Answer(1));
    assert_eq!(STARTED.load(Ordering::SeqCst), 4);
    for (go, landed, n) in [(page_go, page, 5), (counts_go, counts, 6)] {
        go.send(n).unwrap();
        assert_eq!(get(&landed), Landed::Answer(n));
    }
    drop(new_go);
}

#[test]
fn a_question_that_breaks_leaves_nobody_waiting() {
    let f = flights();
    assert_eq!(f.ask(Some("list"), "a", || panic!("a test's own panic")), Landed::Lost);
    assert_eq!(f.ask(Some("list"), "a", || 3), Landed::Answer(3));
}
