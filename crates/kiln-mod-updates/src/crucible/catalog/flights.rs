//! One request for one question: who asks what is being asked already waits for that answer, and in a lane (the list,
//! its counts) a newer question ends the wait for the older one. The older question's request is not cut off: its
//! answer is kept on the disk for whoever goes back to it.

use std::collections::HashMap;
use std::sync::{Arc, Condvar, Mutex, OnceLock};

/// None: the work ended without an answer (it panicked, or had no thread).
type Slot<T> = Arc<OnceLock<Option<T>>>;

struct State<T> {
    /// The question asked last, by lane.
    newest: HashMap<&'static str, String>,
    /// The questions being asked now.
    running: HashMap<String, Slot<T>>,
}

pub struct Flights<T> {
    state: Mutex<State<T>>,
    bell: Condvar,
}

/// How a wait ended.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Landed<T> {
    Answer(T),
    /// A newer question of the lane took its place.
    Canceled,
    Lost,
}

impl<T> Default for Flights<T> {
    fn default() -> Self {
        Flights { state: Mutex::new(State { newest: HashMap::new(), running: HashMap::new() }), bell: Condvar::new() }
    }
}

/// Lands a flight however its work ended, so that nobody waits for good.
struct Landing<T: 'static> {
    flights: &'static Flights<T>,
    key: String,
    slot: Slot<T>,
}

impl<T> Drop for Landing<T> {
    fn drop(&mut self) {
        let _ = self.slot.set(None);
        self.flights.lock().running.remove(&self.key);
        self.flights.bell.notify_all();
    }
}

impl<T: Clone + Send + Sync + 'static> Flights<T> {
    /// The answer to `key`: `work`'s, or that of the same question asked by somebody else right now. Blocks.
    pub fn ask(&'static self, lane: Option<&'static str>, key: &str, work: impl FnOnce() -> T + Send + 'static) -> Landed<T> {
        let mut state = self.lock();
        if let Some(lane) = lane
            && state.newest.insert(lane, key.to_string()).is_some_and(|old| old != key)
        {
            self.bell.notify_all();
        }
        let slot = match state.running.get(key) {
            Some(slot) => slot.clone(),
            None => {
                let slot = Slot::<T>::default();
                state.running.insert(key.to_string(), slot.clone());
                let landing = Landing { flights: self, key: key.to_string(), slot: slot.clone() };
                drop(state);
                // (a thread that cannot start drops the landing with the closure)
                let _ = std::thread::Builder::new().name("kiln-browse".into()).spawn(move || {
                    let answer = work();
                    let _ = landing.slot.set(Some(answer));
                });
                state = self.lock();
                slot
            }
        };
        loop {
            if let Some(answer) = slot.get() {
                return answer.clone().map_or(Landed::Lost, Landed::Answer);
            }
            if lane.is_some_and(|lane| state.newest.get(lane).is_some_and(|newest| newest != key)) {
                return Landed::Canceled;
            }
            state = self.bell.wait(state).unwrap_or_else(|e| e.into_inner());
        }
    }
}

impl<T> Flights<T> {
    fn lock(&self) -> std::sync::MutexGuard<'_, State<T>> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }
}
