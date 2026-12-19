use clap::{Parser, Subcommand};
use fluxlsm::bench::run_benchmark;
use fluxlsm::cluster::{run_tcp_server, ClusterMesh};
use fluxlsm::config::Config;
use fluxlsm::lsm::LsmEngine;
use fluxlsm::tui::run_tui;
use std::path::Path;
use std::sync::Arc;
use tokio::sync::Mutex;

#[derive(Parser)]
#[command(name = "fluxlsm", version, about = "Real-time replicated LSM-tree KV engine with live compaction and WAL visualizers")]
struct Cli {
    /// Path to TOML configuration file
    #[arg(long, default_value = "./data/fluxlsm/config.toml")]
    config: String,

    #[command(subcommand)]
    command: Option<Commands>,
}

#[derive(Subcommand)]
enum Commands {
    /// Launch the interactive TUI dashboard (default)
    Tui,
    /// Run a real TCP JSON-line server backed by LsmEngine
    Server {
        #[arg(long, default_value = "127.0.0.1:7441")]
        listen: String,
    },
    /// Run reproducible storage benchmarks
    Bench {
        #[arg(long, default_value_t = 2000)]
        ops: usize,
    },
    /// Run a short headless cluster replication & anti-entropy demo
    Demo,
}

#[tokio::main]
async fn main() {
    if let Err(err) = real_main().await {
        eprintln!("fluxlsm error: {err}");
        std::process::exit(1);
    }
}

async fn real_main() -> anyhow::Result<()> {
    let cli = Cli::parse();
    let cfg_path = Path::new(&cli.config);
    let config = Config::load_or_default(cfg_path)?;

    match cli.command.unwrap_or(Commands::Tui) {
        Commands::Tui => {
            let mesh = ClusterMesh::open_demo(
                &config.data_dir,
                config.memtable_max_bytes,
                config.compaction_policy,
            )?;
            run_tui(config, cli.config, mesh)?;
        }
        Commands::Server { listen } => {
            let engine = LsmEngine::open(
                &config.node_id,
                &config.data_dir,
                config.memtable_max_bytes,
                config.l0_compaction_threshold,
                config.level_multiplier,
                config.compaction_policy,
            )?;
            run_tcp_server(&listen, Arc::new(Mutex::new(engine))).await?;
        }
        Commands::Bench { ops } => {
            let report = run_benchmark(ops)?;
            println!("=== fluxlsm benchmark ({} ops) ===", report.ops);
            println!("Sequential Writes : {:>10.0} ops/s", report.write_ops_per_sec);
            println!("Point Reads       : {:>10.0} ops/s", report.read_ops_per_sec);
            println!("Range Scan (100)  : {:>10.3} ms", report.scan_ms);
            println!("SSTables Created  : {:>10}", report.sstables);
            println!("Compactions Run   : {:>10}", report.compactions);
            println!("Disk Footprint    : {:>10.1} KB", report.disk_kb);
        }
        Commands::Demo => {
            let mut mesh = ClusterMesh::open_demo(
                "./data/fluxlsm-demo",
                config.memtable_max_bytes,
                config.compaction_policy,
            )?;
            println!("1) Writing 15 keys across 3-node mesh...");
            for i in 0..15 {
                mesh.put_replicated(&format!("item:{i:02}"), &format!("val-{i}"))?;
            }
            println!(
                "   Digests: a={:#010x} b={:#010x} c={:#010x}",
                mesh.nodes[0].merkle_digest(),
                mesh.nodes[1].merkle_digest(),
                mesh.nodes[2].merkle_digest()
            );
            println!("2) Partitioning node-b and writing 'split:key' to node-a...");
            mesh.toggle_partition(1);
            mesh.put_replicated("split:key", "after-partition")?;
            println!(
                "   Digests: a={:#010x} b={:#010x} (diverged!)",
                mesh.nodes[0].merkle_digest(),
                mesh.nodes[1].merkle_digest()
            );
            println!("3) Healing partition and running Merkle anti-entropy sync...");
            mesh.toggle_partition(1);
            let repaired = mesh.anti_entropy_sync()?;
            println!(
                "   Repaired {repaired} key(s). Digests: a={:#010x} b={:#010x}",
                mesh.nodes[0].merkle_digest(),
                mesh.nodes[1].merkle_digest()
            );
        }
    }

    Ok(())
}
