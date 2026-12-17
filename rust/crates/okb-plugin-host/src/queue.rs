//! The bounded per-plugin event queue. Pure logic, no wasmtime.

use std::collections::VecDeque;

/// One unit of work for a plugin worker.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Event {
    /// A page request; never dropped.
    Page {
        page: u64,
        request: u64,
        message: String,
    },
    /// A DCS event; `SelfData` and `MissionTime` are droppable.
    Dcs { name: String, payload: String },
    /// The plugin timer fired; droppable.
    Timer,
    /// Stop the plugin; bypasses the capacity.
    Stop,
}

impl Event {
    /// Whether this event may be dropped to make room (it is superseded by a
    /// later one of the same kind).
    pub fn droppable(&self) -> bool {
        match self {
            Event::Dcs { name, .. } => name == "SelfData" || name == "MissionTime",
            Event::Timer => true,
            Event::Page { .. } | Event::Stop => false,
        }
    }
}

/// What `Queue::push` did with an event.
#[derive(Debug, PartialEq, Eq)]
pub enum Push {
    /// Queued (possibly after dropping the oldest droppable event).
    Queued,
    /// Not queued: the queue is full of events that cannot be dropped.
    Rejected(Event),
}

/// A FIFO of at most `capacity` events (`Stop` excepted).
pub struct Queue {
    items: VecDeque<Event>,
    capacity: usize,
}

impl Queue {
    pub fn new(capacity: usize) -> Self {
        Self {
            items: VecDeque::new(),
            capacity,
        }
    }

    /// Queues `event`. When full, the oldest droppable event makes room; if
    /// there is none the new event is handed back as `Rejected`.
    pub fn push(&mut self, event: Event) -> Push {
        if event != Event::Stop && self.items.len() >= self.capacity {
            match self.items.iter().position(Event::droppable) {
                Some(oldest) => {
                    self.items.remove(oldest);
                }
                None => return Push::Rejected(event),
            }
        }
        self.items.push_back(event);
        Push::Queued
    }

    pub fn pop(&mut self) -> Option<Event> {
        self.items.pop_front()
    }

    pub fn has_timer(&self) -> bool {
        self.items.contains(&Event::Timer)
    }

    /// Removes and returns everything queued.
    pub fn drain(&mut self) -> Vec<Event> {
        self.items.drain(..).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dcs(name: &str, payload: &str) -> Event {
        Event::Dcs {
            name: name.into(),
            payload: payload.into(),
        }
    }

    fn page(request: u64) -> Event {
        Event::Page {
            page: 1,
            request,
            message: String::new(),
        }
    }

    #[test]
    fn overflow_drops_oldest_superseded_first() {
        let mut q = Queue::new(256);
        // Mixed: index 0 other, 1 SelfData(first), 2 page, 3 MissionTime, ...
        q.push(dcs("Other", "keep"));
        q.push(dcs("SelfData", "oldest"));
        q.push(page(1));
        q.push(dcs("MissionTime", "mt"));
        for i in 0..252 {
            q.push(if i % 2 == 0 {
                dcs("SelfData", &format!("s{i}"))
            } else {
                page(100 + i)
            });
        }
        assert_eq!(q.items.len(), 256);
        assert_eq!(q.push(dcs("SelfData", "new")), Push::Queued);
        assert_eq!(q.items.len(), 256);
        assert!(!q.items.contains(&dcs("SelfData", "oldest")));
        assert!(q.items.contains(&dcs("Other", "keep")));
        assert!(q.items.contains(&dcs("MissionTime", "mt")));
        assert_eq!(q.items.back(), Some(&dcs("SelfData", "new")));
    }

    #[test]
    fn overflow_rejects_page_request_as_busy() {
        let mut q = Queue::new(256);
        for i in 0..256 {
            assert_eq!(q.push(page(i)), Push::Queued);
        }
        assert_eq!(q.push(page(999)), Push::Rejected(page(999)));
        assert_eq!(q.items.len(), 256);
    }

    #[test]
    fn page_request_displaces_droppable_when_full() {
        let mut q = Queue::new(2);
        q.push(page(1));
        q.push(Event::Timer);
        assert_eq!(q.push(page(2)), Push::Queued);
        assert_eq!(q.drain(), vec![page(1), page(2)]);
    }

    #[test]
    fn stop_bypasses_capacity() {
        let mut q = Queue::new(1);
        q.push(page(1));
        assert_eq!(q.push(Event::Stop), Push::Queued);
        assert_eq!(q.drain(), vec![page(1), Event::Stop]);
    }

    #[test]
    fn order_preserved() {
        let mut q = Queue::new(8);
        q.push(page(1));
        q.push(dcs("A", "1"));
        q.push(Event::Timer);
        q.push(page(2));
        assert_eq!(q.pop(), Some(page(1)));
        assert_eq!(q.pop(), Some(dcs("A", "1")));
        assert_eq!(q.pop(), Some(Event::Timer));
        assert_eq!(q.pop(), Some(page(2)));
        assert_eq!(q.pop(), None);
    }
}
