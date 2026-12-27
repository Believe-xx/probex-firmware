// SPDX-License-Identifier: BSD-3-Clause
//! Run through scripts/check_ob_xip.sh. Only the ignored test opens USB.
use probex_core::{RegionDumpRequest, RegionFrame, RegionSet, SampleRegion, Session};
use probex_proto::MemoryReadMethod::Sba;
use probex_transport_native::{resolve_all, UsbTransport};
use std::{error::Error, time::Duration};

type Result = std::result::Result<(), Box<dyn Error>>;
const SERIAL: &str = "PXOB-8B645F04";
const ADDRESS: u64 = 0x8000_0000;
const XIP: [u8; 4] = 0x464c_457fu32.to_le_bytes();
const FRAME: u32 = 480;
const JTAG: u32 = 30_000_000;
const SOAK: u32 = 2_000_000;

#[derive(Default, Debug)]
struct Audit {
    frames: u32,
    samples: u32,
    malformed: u32,
    late: u32,
    different: u32,
    first: Option<(u16, u32, Vec<u8>)>,
    previous: Option<u64>,
    min: Option<u64>,
    max: u64,
    bad_gaps: u32,
}

impl Audit {
    fn accept(&mut self, frame: RegionFrame, requested: u32) {
        let count = requested.saturating_sub(self.samples).min(FRAME);
        if frame.sequence as u32 != self.frames
            || frame.next_sample != self.samples
            || frame.probe_cpu_hz != 360_000_000
            || frame.region_count != 1
            || frame.sample_bytes != 4
            || count == 0
            || frame.sets.len() != count as usize
        {
            self.malformed += 1;
        }
        self.frames += 1;
        self.late += u32::from(frame.late);
        // Drain the entire finite capture, even after a bad word. A mismatch
        // must never shift the index of later samples or hide a timing error.
        for set in frame.sets {
            if set.bytes != XIP {
                self.different += 1;
                if self.first.is_none() {
                    self.first = Some((frame.sequence, self.samples, set.bytes));
                }
            }
            if let Some(prev) = self.previous {
                let gap = set.cycles.saturating_sub(prev);
                self.min = Some(self.min.map_or(gap, |min| min.min(gap)));
                self.max = self.max.max(gap);
                self.bad_gaps += u32::from(!(1710..=1890).contains(&gap));
            }
            self.previous = Some(set.cycles);
            self.samples += 1;
        }
    }

    fn passed(&self, requested: u32) -> bool {
        self.samples == requested
            && self.frames == requested.div_ceil(FRAME)
            && self.malformed == 0
            && self.late == 0
            && self.different == 0
            && self.bad_gaps == 0
    }
}

fn run(session: &mut Session) -> Result {
    let support = session.enumerate_jtag()?;
    if support.maximum_hz != JTAG
        || !support.frequencies_hz.contains(&JTAG)
        || support.cjtag_frequencies_hz.iter().max() != Some(&25_000_000)
        || session.interface_info().map(|info| info.idcode) != Some(0x1000_563d)
        || !session.hart_state(0)?.running
    {
        return Err("unexpected JTAG capabilities, target ID or hart state".into());
    }
    let before = session.usb_diagnostics()?;
    for _ in 0..2 {
        let word = session.read_memory_via(ADDRESS, 4, 4, Sba)?;
        if word != XIP {
            return Err(format!("SBA {ADDRESS:#x}: expected {XIP:02x?}, got {word:02x?}").into());
        }
    }
    for (label, count) in [
        ("batch", 2),
        ("batch", 3),
        ("batch", FRAME),
        ("smoke", 4096),
        ("soak1", SOAK),
        ("soak2", SOAK),
    ] {
        let request = RegionDumpRequest {
            regions: vec![SampleRegion {
                address: ADDRESS,
                length: 4,
                access_size: 4,
            }],
            period_us: 5,
            sample_count: count,
            samples_per_frame: FRAME as u16,
        };
        let mut audit = Audit::default();
        session.periodic_region_dump_into(&request, &mut |frame| audit.accept(frame, count))?;
        println!("{label} requested={count} expected={XIP:02x?} {audit:?}");
        if !audit.passed(count) {
            return Err(format!("{label} failed: {audit:?}").into());
        }
        if session.dmi_read(0x38)? & 0x0071_f000 != 0 || !session.hart_state(0)?.running {
            return Err("SBA busy/error or target no longer running".into());
        }
    }
    let after = session.usb_diagnostics()?;
    if before.usb_resets.is_none()
        || before.usb_disconnects.is_none()
        || before.usb_resets != after.usb_resets
        || before.usb_disconnects != after.usb_disconnects
    {
        return Err("USB reset/disconnect counters unavailable or changed".into());
    }
    Ok(())
}

#[test]
#[ignore = "requires exclusive access to PXOB-8B645F04 with HPM5100EVK running"]
fn ob_xip_hardware() -> Result {
    let mut matches = resolve_all()?
        .into_iter()
        .filter(|probe| probe.description().serial_number.as_deref() == Some(SERIAL));
    let probe = matches.next().ok_or("OB serial not found")?;
    if matches.next().is_some() {
        return Err("duplicate OB serial".into());
    }
    println!("probe={:?}", probe.description());
    let mut session = Session::new(Box::new(UsbTransport::open_resolved(
        &probe,
        Duration::from_secs(5),
    )?));
    session.init()?;
    let info = session.firmware_info()?;
    println!("firmware={info:?}");
    if info.profile_id != 4 || info.profile_name != "probex_ob" {
        return Err("wrong OB profile".into());
    }
    let result = (|| {
        if session.configure_transport(1, JTAG)? != JTAG {
            return Err("wrong JTAG clock".into());
        }
        run(&mut session)
    })();
    let release = session.release_transport();
    println!("release={release:?}");
    result?;
    release?;
    Ok(())
}

fn frame(index: u16, count: u32) -> RegionFrame {
    let start = u32::from(index) * FRAME;
    RegionFrame {
        sequence: index,
        next_sample: start,
        probe_cpu_hz: 360_000_000,
        region_count: 1,
        sample_bytes: 4,
        late: false,
        sets: (start..start + count)
            .map(|i| RegionSet {
                cycles: u64::from(i) * 1800,
                bytes: XIP.to_vec(),
            })
            .collect(),
    }
}

#[test]
fn two_million_with_short_tail() {
    let mut audit = Audit::default();
    for i in 0..4167 {
        audit.accept(frame(i, if i == 4166 { 320 } else { 480 }), SOAK);
    }
    assert!(audit.passed(SOAK));
}

#[test]
fn mismatches_do_not_truncate_a_frame() {
    let mut audit = Audit::default();
    for index in 0..9 {
        let mut f = frame(index, if index == 8 { 256 } else { 480 });
        for set in &mut f.sets {
            if [550, 1027, 1505].contains(&(set.cycles / 1800)) {
                set.bytes[2] = 0x6c;
            }
        }
        audit.accept(f, 4096);
    }
    assert!(!audit.passed(4096));
    assert_eq!(
        (audit.samples, audit.different, audit.malformed),
        (4096, 3, 0)
    );
    assert_eq!(audit.first, Some((1, 550, vec![0x7f, 0x45, 0x6c, 0x46])));
}

#[test]
fn reject_bad_boundary_late_and_missing_data() {
    let mut first = Audit::default();
    first.accept(frame(0, 480), 482);
    assert!(!first.passed(482));
    for fault in 0..5 {
        let mut audit = Audit::default();
        audit.accept(frame(0, 480), 482);
        let mut last = frame(1, 2);
        match fault {
            0 => {
                for set in &mut last.sets {
                    set.cycles += 91;
                }
            }
            1 => last.late = true,
            2 => last.sequence = 0,
            3 => last.next_sample += 1,
            _ => {
                last.sets.pop();
            }
        }
        audit.accept(last, 482);
        assert!(!audit.passed(482));
    }
}

#[test]
fn replay_backend_frames() -> Result {
    // Optional archive from the independent wire test. No USB frame headers.
    let data = std::fs::read(std::env::var("PROBEX_OB_RAW_480")?)?;
    let mut audit = Audit::default();
    for payload in data.chunks(probex_core::REGION_RESPONSE_HEADER + FRAME as usize * 12) {
        audit.accept(RegionFrame::parse(payload)?, 48000);
    }
    println!("replay {audit:?}");
    assert!(audit.passed(48000));
    Ok(())
}
