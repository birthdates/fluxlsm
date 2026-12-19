use crate::config::CompactionPolicy;
use crate::error::Result;
use crate::lsm::{now_ms, LsmEngine};
use std::fs;
use std::time::Instant;

pub struct BenchReport {
    pub ops: usize,
    pub write_ops_per_sec: f64,
    pub read_ops_per_sec: f64,
    pub scan_ms: f64,
    pub sstables: usize,
    pub compactions: u64,
    pub disk_kb: f64,
}

pub fn run_benchmark(ops: usize) -> Result<BenchReport> {
    let dir = std::env::temp_dir().join(format!("fluxlsm-bench-{}", now_ms()));
    fs::create_dir_all(&dir)?;
    let mut engine = LsmEngine::open(
        "bench-node",
        &dir,
        4096,
        4,
        4,
        CompactionPolicy::Leveled,
    )?;

    let t0 = Instant::now();
    for i in 0..ops {
        engine.put(format!("key:{i:06}"), format!("val:{i:06}:payload-0123456789"))?;
    }
    let write_elapsed = t0.elapsed().as_secs_f64().max(1e-6);

    let t1 = Instant::now();
    for i in 0..ops {
        let _ = engine.get(&format!("key:{i:06}"))?;
    }
    let read_elapsed = t1.elapsed().as_secs_f64().max(1e-6);

    let t2 = Instant::now();
    let _ = engine.scan("key:000", 100)?;
    let scan_ms = t2.elapsed().as_secs_f64() * 1000.0;

    let report = BenchReport {
        ops,
        write_ops_per_sec: ops as f64 / write_elapsed,
        read_ops_per_sec: ops as f64 / read_elapsed,
        scan_ms,
        sstables: engine.sstable_count(),
        compactions: engine.total_compactions,
        disk_kb: engine.total_disk_bytes() as f64 / 1024.0,
    };

    let _ = fs::remove_dir_all(&dir);
    Ok(report)
}
