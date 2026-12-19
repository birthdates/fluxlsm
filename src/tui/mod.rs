use crate::cluster::ClusterMesh;
use crate::config::{CompactionPolicy, Config, ThemeName};
use crate::error::Result;
use crate::lsm::wal::WalOp;
use crate::lsm::MAX_LEVELS;
use crossterm::event::{self, DisableMouseCapture, EnableMouseCapture, Event, KeyCode, KeyEventKind, MouseEventKind};
use crossterm::execute;
use crossterm::terminal::{disable_raw_mode, enable_raw_mode, EnterAlternateScreen, LeaveAlternateScreen};
use ratatui::layout::{Constraint, Direction, Layout, Rect};
use ratatui::style::{Color, Modifier, Style};
use ratatui::text::{Line, Span};
use ratatui::widgets::{Block, Borders, Clear, Gauge, List, ListItem, Paragraph, Row, Sparkline, Table, Tabs, Wrap};
use ratatui::{Frame, Terminal};
use std::collections::VecDeque;
use std::io;
use std::path::Path;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Tab {
    Overview,
    LsmTree,
    Wal,
    Cluster,
    Explorer,
}

impl Tab {
    const ALL: [Tab; 5] = [Tab::Overview, Tab::LsmTree, Tab::Wal, Tab::Cluster, Tab::Explorer];

    fn title(self) -> &'static str {
        match self {
            Tab::Overview => "1 Overview",
            Tab::LsmTree => "2 LSM Tree",
            Tab::Wal => "3 WAL",
            Tab::Cluster => "4 Cluster",
            Tab::Explorer => "5 Explorer",
        }
    }

    fn index(self) -> usize {
        match self {
            Tab::Overview => 0,
            Tab::LsmTree => 1,
            Tab::Wal => 2,
            Tab::Cluster => 3,
            Tab::Explorer => 4,
        }
    }
}

struct Palette {
    bg: Color,
    accent: Color,
    accent2: Color,
    ok: Color,
    warn: Color,
    danger: Color,
    muted: Color,
    text: Color,
}

impl Palette {
    fn for_theme(theme: ThemeName) -> Self {
        match theme {
            ThemeName::Ocean => Self {
                bg: Color::Reset,
                accent: Color::Cyan,
                accent2: Color::Blue,
                ok: Color::Green,
                warn: Color::Yellow,
                danger: Color::Red,
                muted: Color::DarkGray,
                text: Color::White,
            },
            ThemeName::Amber => Self {
                bg: Color::Reset,
                accent: Color::Yellow,
                accent2: Color::Rgb(255, 165, 0),
                ok: Color::LightGreen,
                warn: Color::Rgb(255, 190, 90),
                danger: Color::Red,
                muted: Color::DarkGray,
                text: Color::White,
            },
            ThemeName::Nord => Self {
                bg: Color::Reset,
                accent: Color::Rgb(136, 192, 208),
                accent2: Color::Rgb(129, 161, 193),
                ok: Color::Rgb(163, 190, 140),
                warn: Color::Rgb(235, 203, 139),
                danger: Color::Rgb(191, 97, 106),
                muted: Color::Rgb(76, 86, 106),
                text: Color::Rgb(236, 239, 244),
            },
            ThemeName::Solarized => Self {
                bg: Color::Reset,
                accent: Color::Rgb(42, 161, 152),
                accent2: Color::Rgb(38, 139, 210),
                ok: Color::Rgb(133, 153, 0),
                warn: Color::Rgb(181, 137, 0),
                danger: Color::Rgb(220, 50, 47),
                muted: Color::Rgb(101, 123, 131),
                text: Color::Rgb(238, 232, 213),
            },
        }
    }
}

pub struct App {
    pub config: Config,
    pub config_path: String,
    pub mesh: ClusterMesh,
    pub tab: Tab,
    pub show_help: bool,
    pub input_mode: bool,
    pub input: String,
    pub status_msg: String,
    pub throughput_history: VecDeque<u64>,
    pub tick_counter: u64,
    pub demo_seq: u64,
    pub output_lines: VecDeque<String>,
}

impl App {
    pub fn new(config: Config, config_path: String, mesh: ClusterMesh) -> Self {
        let mut throughput_history = VecDeque::with_capacity(60);
        for _ in 0..40 {
            throughput_history.push_back(0);
        }
        let mut app = Self {
            config,
            config_path,
            mesh,
            tab: Tab::Overview,
            show_help: false,
            input_mode: false,
            input: String::new(),
            status_msg: "Ready — press ? for help, : to run commands, Space to toggle live traffic".to_string(),
            throughput_history,
            tick_counter: 0,
            demo_seq: 1,
            output_lines: VecDeque::with_capacity(40),
        };
        app.seed_demo_if_empty();
        app
    }

    fn seed_demo_if_empty(&mut self) {
        if self.mesh.primary().key_count() > 0 {
            return;
        }
        let samples = [
            ("session:101", "user=alice region=us-east"),
            ("session:102", "user=bob region=eu-west"),
            ("player:atlas", "hp=98 score=4210 guild=strata"),
            ("player:nova", "hp=84 score=3980 guild=flux"),
            ("config:compaction", "leveled-v1"),
            ("config:replication", "lww-merkle-async"),
            ("metrics:qps", "1420"),
            ("metrics:p99_ms", "1.8"),
        ];
        for (k, v) in samples {
            let _ = self.mesh.put_replicated(k, v);
        }
        self.mesh.log("preloaded 8 demo records across 3 cluster nodes");
        self.push_output("Preloaded 8 demo records across node-a, node-b, node-c.");
    }

    fn push_output(&mut self, msg: impl Into<String>) {
        if self.output_lines.len() >= 40 {
            self.output_lines.pop_front();
        }
        self.output_lines.push_back(msg.into());
    }

    fn tick(&mut self) {
        self.tick_counter += 1;
        let mut ops_this_tick = 0u64;
        if self.config.auto_traffic && self.tick_counter % 3 == 0 {
            let k = format!("stream:{:04}", self.demo_seq % 96);
            let v = format!("tick={} payload={}", self.tick_counter, self.demo_seq * 17);
            if self.mesh.put_replicated(&k, &v).is_ok() {
                ops_this_tick += 1;
            }
            if self.demo_seq % 9 == 0 {
                let del_k = format!("stream:{:04}", (self.demo_seq.saturating_sub(15)) % 96);
                let _ = self.mesh.delete_replicated(&del_k);
                ops_this_tick += 1;
            }
            self.demo_seq += 1;
        }
        if self.tick_counter % 15 == 0 {
            let _ = self.mesh.anti_entropy_sync();
        }
        if self.throughput_history.len() >= 60 {
            self.throughput_history.pop_front();
        }
        self.throughput_history.push_back(ops_this_tick.max(1));
    }

    fn execute_command(&mut self, raw: &str) {
        let cmd = raw.trim();
        if cmd.is_empty() {
            return;
        }
        let parts: Vec<&str> = cmd.split_whitespace().collect();
        match parts[0].to_lowercase().as_str() {
            "put" if parts.len() >= 3 => {
                let key = parts[1];
                let val = parts[2..].join(" ");
                match self.mesh.put_replicated(key, &val) {
                    Ok(_) => {
                        self.status_msg = format!("PUT {key} = {val}");
                        self.push_output(format!("OK put {key} = {val}"));
                    }
                    Err(e) => self.status_msg = format!("Error: {e}"),
                }
            }
            "get" if parts.len() == 2 => {
                let key = parts[1];
                match self.mesh.primary_mut().get(key) {
                    Ok(Some(v)) => {
                        self.status_msg = format!("{key} => {v}");
                        self.push_output(format!("GET {key} => {v}"));
                    }
                    Ok(None) => {
                        self.status_msg = format!("{key} => (not found)");
                        self.push_output(format!("GET {key} => (nil)"));
                    }
                    Err(e) => self.status_msg = format!("Error: {e}"),
                }
            }
            "del" | "delete" if parts.len() == 2 => {
                let key = parts[1];
                match self.mesh.delete_replicated(key) {
                    Ok(_) => {
                        self.status_msg = format!("DEL {key}");
                        self.push_output(format!("OK del {key}"));
                    }
                    Err(e) => self.status_msg = format!("Error: {e}"),
                }
            }
            "scan" => {
                let prefix = parts.get(1).copied().unwrap_or("");
                match self.mesh.primary().scan(prefix, 12) {
                    Ok(items) => {
                        self.push_output(format!("SCAN '{prefix}' -> {} matches:", items.len()));
                        for (k, v) in items {
                            self.push_output(format!("  {k} = {v}"));
                        }
                        self.status_msg = format!("Scanned prefix '{prefix}'");
                    }
                    Err(e) => self.status_msg = format!("Error: {e}"),
                }
            }
            "compact" => match self.mesh.primary_mut().compact_all() {
                Ok(n) => {
                    self.status_msg = format!("Compacted {n} level(s)");
                    self.push_output(format!("OK compacted {n} level(s)"));
                }
                Err(e) => self.status_msg = format!("Error: {e}"),
            },
            "burst" => {
                let n: usize = parts.get(1).and_then(|s| s.parse().ok()).unwrap_or(20);
                let n = n.min(200);
                for i in 0..n {
                    let k = format!("burst:{:04}", (self.demo_seq as usize + i) % 500);
                    let v = format!("payload-{i}-data-block");
                    let _ = self.mesh.put_replicated(&k, &v);
                }
                self.demo_seq += n as u64;
                self.status_msg = format!("Ingested burst of {n} replicated keys");
                self.push_output(format!("OK burst {n} keys"));
            }
            "sync" => match self.mesh.anti_entropy_sync() {
                Ok(r) => {
                    self.status_msg = format!("Anti-entropy sync complete ({r} repaired)");
                    self.push_output(format!("OK sync repaired {r} keys"));
                }
                Err(e) => self.status_msg = format!("Error: {e}"),
            },
            "replay" => match self.mesh.primary_mut().replay_wal() {
                Ok(n) => {
                    self.status_msg = format!("WAL replayed ({n} records verified)");
                    self.push_output(format!("OK wal replay ({n} records)"));
                }
                Err(e) => self.status_msg = format!("Error: {e}"),
            },
            "theme" if parts.len() == 2 => {
                if let Some(t) = ThemeName::from_name(parts[1]) {
                    self.config.theme = t;
                    let _ = self.config.save(Path::new(&self.config_path));
                    self.status_msg = format!("Theme set to '{}'", t.as_str());
                } else {
                    self.status_msg = "Unknown theme (use ocean, amber, nord, solarized)".to_string();
                }
            }
            "policy" if parts.len() == 2 => {
                if let Some(p) = CompactionPolicy::from_name(parts[1]) {
                    self.config.compaction_policy = p;
                    self.mesh.set_policy(p);
                    let _ = self.config.save(Path::new(&self.config_path));
                    self.status_msg = format!("Compaction policy set to '{}'", p.as_str());
                } else {
                    self.status_msg = "Unknown policy (use leveled, tiered, fifo)".to_string();
                }
            }
            _ => {
                self.status_msg = "Commands: put k v | get k | del k | scan [p] | compact | burst [n] | sync | replay | theme <name> | policy <name>".to_string();
            }
        }
    }
}

pub fn run_tui(config: Config, config_path: String, mesh: ClusterMesh) -> Result<()> {
    enable_raw_mode()?;
    let mut stdout = io::stdout();
    execute!(stdout, EnterAlternateScreen, EnableMouseCapture)?;
    let backend = ratatui::backend::CrosstermBackend::new(stdout);
    let mut terminal = Terminal::new(backend)?;

    let mut app = App::new(config, config_path, mesh);
    let tick_rate = Duration::from_millis(250);
    let mut last_tick = Instant::now();

    let res = loop {
        terminal.draw(|f| draw_ui(f, &app))?;

        let timeout = tick_rate
            .checked_sub(last_tick.elapsed())
            .unwrap_or_else(|| Duration::from_secs(0));

        if event::poll(timeout)? {
            match event::read()? {
                Event::Key(key) if key.kind == KeyEventKind::Press => {
                    if app.input_mode {
                        match key.code {
                            KeyCode::Enter => {
                                let cmd = std::mem::take(&mut app.input);
                                app.input_mode = false;
                                app.execute_command(&cmd);
                            }
                            KeyCode::Esc => {
                                app.input.clear();
                                app.input_mode = false;
                            }
                            KeyCode::Backspace => {
                                app.input.pop();
                            }
                            KeyCode::Char(c) => app.input.push(c),
                            _ => {}
                        }
                    } else {
                        match key.code {
                            KeyCode::Char('q') => break Ok(()),
                            KeyCode::Char('?') => app.show_help = !app.show_help,
                            KeyCode::Esc => app.show_help = false,
                            KeyCode::Char('1') => app.tab = Tab::Overview,
                            KeyCode::Char('2') => app.tab = Tab::LsmTree,
                            KeyCode::Char('3') => app.tab = Tab::Wal,
                            KeyCode::Char('4') => app.tab = Tab::Cluster,
                            KeyCode::Char('5') => app.tab = Tab::Explorer,
                            KeyCode::Tab => {
                                let next = (app.tab.index() + 1) % Tab::ALL.len();
                                app.tab = Tab::ALL[next];
                            }
                            KeyCode::Char(':') | KeyCode::Char('/') => {
                                app.input_mode = true;
                                app.input.clear();
                            }
                            KeyCode::Char(' ') => {
                                app.config.auto_traffic = !app.config.auto_traffic;
                                app.status_msg = format!(
                                    "Live traffic {}",
                                    if app.config.auto_traffic { "RESUMED" } else { "PAUSED" }
                                );
                            }
                            KeyCode::Char('c') => {
                                if let Ok(n) = app.mesh.primary_mut().compact_all() {
                                    app.status_msg = format!("Manual compaction finished ({n} levels)");
                                }
                            }
                            KeyCode::Char('b') => {
                                app.execute_command("burst 20");
                            }
                            KeyCode::Char('s') => {
                                app.execute_command("sync");
                            }
                            KeyCode::Char('p') => {
                                app.mesh.toggle_partition(1);
                                app.status_msg = "Toggled network partition on node-b".to_string();
                            }
                            KeyCode::Char('o') => {
                                app.mesh.toggle_partition(2);
                                app.status_msg = "Toggled network partition on node-c".to_string();
                            }
                            KeyCode::Char('u') => {
                                if let Ok(Some(m)) = app.mesh.primary_mut().undo() {
                                    app.status_msg = m;
                                }
                            }
                            KeyCode::Char('r') => {
                                if let Ok(Some(m)) = app.mesh.primary_mut().redo() {
                                    app.status_msg = m;
                                }
                            }
                            KeyCode::Char('t') => {
                                app.config.theme = app.config.theme.next();
                                let _ = app.config.save(Path::new(&app.config_path));
                                app.status_msg = format!("Theme: {}", app.config.theme.as_str());
                            }
                            KeyCode::Char('m') => {
                                app.config.compaction_policy = app.config.compaction_policy.next();
                                app.mesh.set_policy(app.config.compaction_policy);
                                let _ = app.config.save(Path::new(&app.config_path));
                                app.status_msg = format!("Policy: {}", app.config.compaction_policy.as_str());
                            }
                            _ => {}
                        }
                    }
                }
                Event::Mouse(m) => {
                    if let MouseEventKind::Down(_) = m.kind {
                        if m.row <= 2 {
                            let idx = (m.column as usize / 14).min(Tab::ALL.len() - 1);
                            app.tab = Tab::ALL[idx];
                        }
                    }
                }
                _ => {}
            }
        }

        if last_tick.elapsed() >= tick_rate {
            app.tick();
            last_tick = Instant::now();
        }
    };

    disable_raw_mode()?;
    execute!(terminal.backend_mut(), LeaveAlternateScreen, DisableMouseCapture)?;
    terminal.show_cursor()?;
    res
}

fn draw_ui(f: &mut Frame, app: &App) {
    let pal = Palette::for_theme(app.config.theme);
    let chunks = Layout::default()
        .direction(Direction::Vertical)
        .constraints([
            Constraint::Length(3),
            Constraint::Min(10),
            Constraint::Length(3),
        ])
        .split(f.area());

    let titles: Vec<Line> = Tab::ALL.iter().map(|t| Line::from(t.title())).collect();
    let tabs = Tabs::new(titles)
        .block(
            Block::default()
                .borders(Borders::ALL)
                .title(Span::styled(
                    format!(
                        " fluxlsm v0.1.0  |  policy:{}  |  theme:{}  |  merkle:{:#010x} ",
                        app.config.compaction_policy.as_str(),
                        app.config.theme.as_str(),
                        app.mesh.primary().merkle_digest()
                    ),
                    Style::default().fg(pal.accent).add_modifier(Modifier::BOLD),
                )),
        )
        .select(app.tab.index())
        .style(Style::default().fg(pal.muted).bg(pal.bg))
        .highlight_style(Style::default().fg(pal.text).add_modifier(Modifier::BOLD | Modifier::UNDERLINED));
    f.render_widget(tabs, chunks[0]);

    match app.tab {
        Tab::Overview => draw_overview(f, chunks[1], app, &pal),
        Tab::LsmTree => draw_lsm_tree(f, chunks[1], app, &pal),
        Tab::Wal => draw_wal(f, chunks[1], app, &pal),
        Tab::Cluster => draw_cluster(f, chunks[1], app, &pal),
        Tab::Explorer => draw_explorer(f, chunks[1], app, &pal),
    }

    let footer_text = if app.input_mode {
        format!(":{}", app.input)
    } else {
        app.status_msg.clone()
    };
    let footer = Paragraph::new(footer_text)
        .style(Style::default().fg(if app.input_mode { pal.warn } else { pal.text }))
        .block(Block::default().borders(Borders::ALL).title(if app.input_mode {
            " Command (Enter to run, Esc to cancel) "
        } else {
            " Status  [q quit | ? help | : cmd | b burst | c compact | p/o partition | s sync | t theme] "
        }));
    f.render_widget(footer, chunks[2]);

    if app.show_help {
        draw_help_overlay(f, &pal);
    }
}

fn draw_overview(f: &mut Frame, area: Rect, app: &App, pal: &Palette) {
    let rows = Layout::default()
        .direction(Direction::Vertical)
        .constraints([Constraint::Length(5), Constraint::Length(7), Constraint::Min(6)])
        .split(area);

    let eng = app.mesh.primary();
    let ratio = (eng.memtable_bytes as f64 / eng.memtable_max_bytes.max(1) as f64).clamp(0.0, 1.0);
    let gauge = Gauge::default()
        .block(Block::default().borders(Borders::ALL).title(" Active MemTable "))
        .gauge_style(Style::default().fg(pal.accent).add_modifier(Modifier::BOLD))
        .ratio(ratio)
        .label(format!(
            "{} / {} bytes  ({} live entries in MemTable)",
            eng.memtable_bytes,
            eng.memtable_max_bytes,
            eng.memtable.len()
        ));
    f.render_widget(gauge, rows[0]);

    let mid = Layout::default()
        .direction(Direction::Horizontal)
        .constraints([Constraint::Percentage(55), Constraint::Percentage(45)])
        .split(rows[1]);

    let spark_data: Vec<u64> = app.throughput_history.iter().copied().collect();
    let spark = Sparkline::default()
        .block(Block::default().borders(Borders::ALL).title(" Write Throughput Sparkline "))
        .data(&spark_data)
        .style(Style::default().fg(pal.ok));
    f.render_widget(spark, mid[0]);

    let stats = vec![
        Line::from(format!("Total Keys:    {}   | SSTables: {}", eng.key_count(), eng.sstable_count())),
        Line::from(format!("Puts / Dels:   {} / {}  | Gets: {}", eng.total_puts, eng.total_deletes, eng.total_gets)),
        Line::from(format!("Flushes:       {}   | Compactions: {}", eng.total_flushes, eng.total_compactions)),
        Line::from(format!("Bloom Skips:   {}   | Disk: {:.1} KB", eng.bloom_skips, eng.total_disk_bytes() as f64 / 1024.0)),
        Line::from(format!("Repl Ops:      {}   | Sync Rounds: {}", app.mesh.replicated_ops, app.mesh.sync_rounds)),
    ];
    let stat_box = Paragraph::new(stats)
        .block(Block::default().borders(Borders::ALL).title(" Engine Metrics "))
        .style(Style::default().fg(pal.text));
    f.render_widget(stat_box, mid[1]);

    let items: Vec<ListItem> = app
        .mesh
        .logs
        .iter()
        .rev()
        .take(12)
        .map(|l| ListItem::new(format!("• {}", l.message)))
        .collect();
    let log_list = List::new(items)
        .block(Block::default().borders(Borders::ALL).title(" Live Cluster & Engine Feed "))
        .style(Style::default().fg(pal.text));
    f.render_widget(log_list, rows[2]);
}

fn draw_lsm_tree(f: &mut Frame, area: Rect, app: &App, pal: &Palette) {
    let cols = Layout::default()
        .direction(Direction::Horizontal)
        .constraints([Constraint::Percentage(62), Constraint::Percentage(38)])
        .split(area);

    let eng = app.mesh.primary();
    let mut rows = Vec::new();
    for lvl in 0..MAX_LEVELS {
        let count = eng.levels[lvl].len();
        let bytes: u64 = eng.levels[lvl].iter().map(|m| m.size_bytes).sum();
        let entries: usize = eng.levels[lvl].iter().map(|m| m.entry_count).sum();
        let tombs: usize = eng.levels[lvl].iter().map(|m| m.tombstone_count).sum();
        let bar = "█".repeat(count.min(20));
        rows.push(Row::new(vec![
            format!("L{lvl}"),
            format!("{count}"),
            format!("{entries} ({tombs} tomb)"),
            format!("{:.1} KB", bytes as f64 / 1024.0),
            bar,
        ]));
    }

    let table = Table::new(
        rows,
        [
            Constraint::Length(5),
            Constraint::Length(6),
            Constraint::Length(16),
            Constraint::Length(10),
            Constraint::Min(10),
        ],
    )
    .header(
        Row::new(vec!["Lvl", "Files", "Entries", "Size", "Distribution"])
            .style(Style::default().fg(pal.accent).add_modifier(Modifier::BOLD)),
    )
    .block(Block::default().borders(Borders::ALL).title(" LSM-Tree Levels (L0 -> L3) "));
    f.render_widget(table, cols[0]);

    let events: Vec<ListItem> = eng
        .compaction_events
        .iter()
        .rev()
        .take(16)
        .map(|ev| {
            ListItem::new(format!(
                "L{}→L{} [{}] {}→{} entries (-{} tomb)",
                ev.from_level, ev.to_level, ev.policy, ev.inputs, ev.output_entries, ev.dropped_tombstones
            ))
        })
        .collect();
    let ev_box = List::new(events)
        .block(Block::default().borders(Borders::ALL).title(" Compaction History "));
    f.render_widget(ev_box, cols[1]);
}

fn draw_wal(f: &mut Frame, area: Rect, app: &App, pal: &Palette) {
    let eng = app.mesh.primary();
    let items: Vec<ListItem> = eng
        .wal_history
        .iter()
        .rev()
        .take(30)
        .map(|rec| {
            let op_label = match rec.op {
                WalOp::Put => "PUT",
                WalOp::Delete => "DEL",
            };
            let color = match rec.op {
                WalOp::Put => pal.ok,
                WalOp::Delete => pal.danger,
            };
            let val = rec.value.as_deref().unwrap_or("<tombstone>");
            ListItem::new(Line::from(vec![
                Span::styled(format!("#{:05} ", rec.seq), Style::default().fg(pal.muted)),
                Span::styled(format!("[{op_label}] "), Style::default().fg(color).add_modifier(Modifier::BOLD)),
                Span::styled(format!("{} ", rec.key), Style::default().fg(pal.text)),
                Span::styled(format!("= {val} "), Style::default().fg(pal.accent2)),
                Span::styled(format!("crc:{:#010x}", rec.crc32), Style::default().fg(pal.muted)),
            ]))
        })
        .collect();

    let list = List::new(items).block(
        Block::default()
            .borders(Borders::ALL)
            .title(format!(" Write-Ahead Log ({} bytes on disk) ", eng.wal.bytes_written())),
    );
    f.render_widget(list, area);
}

fn draw_cluster(f: &mut Frame, area: Rect, app: &App, pal: &Palette) {
    let rows: Vec<Row> = app
        .mesh
        .peer_status
        .iter()
        .map(|p| {
            let status = if p.partitioned {
                "PARTITIONED"
            } else if p.alive {
                "ONLINE"
            } else {
                "DOWN"
            };
            let color = if p.partitioned {
                pal.warn
            } else if p.alive {
                pal.ok
            } else {
                pal.danger
            };
            Row::new(vec![
                Span::styled(p.id.clone(), Style::default().fg(pal.text)),
                Span::raw(p.addr.clone()),
                Span::styled(status, Style::default().fg(color).add_modifier(Modifier::BOLD)),
                Span::raw(format!("{} ms", p.rtt_ms)),
                Span::raw(format!("{}", p.key_count)),
                Span::styled(format!("{:#010x}", p.merkle), Style::default().fg(pal.accent)),
            ])
        })
        .collect();

    let table = Table::new(
        rows,
        [
            Constraint::Length(10),
            Constraint::Length(18),
            Constraint::Length(14),
            Constraint::Length(8),
            Constraint::Length(8),
            Constraint::Min(14),
        ],
    )
    .header(
        Row::new(vec!["Node", "Address", "Status", "RTT", "Keys", "Merkle Digest"])
            .style(Style::default().fg(pal.accent).add_modifier(Modifier::BOLD)),
    )
    .block(
        Block::default()
            .borders(Borders::ALL)
            .title(" Replicated Cluster Mesh  [p: partition node-b | o: partition node-c | s: anti-entropy sync] "),
    );
    f.render_widget(table, area);
}

fn draw_explorer(f: &mut Frame, area: Rect, app: &App, pal: &Palette) {
    let cols = Layout::default()
        .direction(Direction::Horizontal)
        .constraints([Constraint::Percentage(55), Constraint::Percentage(45)])
        .split(area);

    let keys = app.mesh.primary().scan("", 25).unwrap_or_default();
    let items: Vec<ListItem> = keys
        .iter()
        .map(|(k, v)| ListItem::new(format!("{k} = {v}")))
        .collect();
    let key_list = List::new(items)
        .block(Block::default().borders(Borders::ALL).title(" Live Keyspace (top 25) "))
        .style(Style::default().fg(pal.text));
    f.render_widget(key_list, cols[0]);

    let out: Vec<ListItem> = app
        .output_lines
        .iter()
        .rev()
        .take(25)
        .map(|l| ListItem::new(l.clone()))
        .collect();
    let out_box = List::new(out)
        .block(Block::default().borders(Borders::ALL).title(" REPL Output (: to enter command) "))
        .style(Style::default().fg(pal.accent));
    f.render_widget(out_box, cols[1]);
}

fn draw_help_overlay(f: &mut Frame, pal: &Palette) {
    let area = centered_rect(64, 58, f.area());
    f.render_widget(Clear, area);
    let help_text = vec![
        Line::from(Span::styled("Keyboard Shortcuts", Style::default().fg(pal.accent).add_modifier(Modifier::BOLD))),
        Line::from(""),
        Line::from("  1..5 / Tab   Switch tabs (or click tab bar)"),
        Line::from("  : or /       Open command prompt (put/get/del/scan/compact/sync)"),
        Line::from("  Space        Pause / resume live auto-traffic"),
        Line::from("  b            Ingest burst of 20 replicated keys"),
        Line::from("  c            Trigger manual full compaction"),
        Line::from("  p / o        Toggle network partition on node-b / node-c"),
        Line::from("  s            Run Merkle anti-entropy sync"),
        Line::from("  u / r        Undo / redo last mutation"),
        Line::from("  m            Cycle compaction policy (leveled/tiered/fifo)"),
        Line::from("  t            Cycle UI theme (ocean/amber/nord/solarized)"),
        Line::from("  ? / Esc      Toggle / close this help overlay"),
        Line::from("  q            Quit"),
    ];
    let p = Paragraph::new(help_text)
        .wrap(Wrap { trim: false })
        .block(Block::default().borders(Borders::ALL).title(" Help "));
    f.render_widget(p, area);
}

fn centered_rect(percent_x: u16, percent_y: u16, r: Rect) -> Rect {
    let popup_layout = Layout::default()
        .direction(Direction::Vertical)
        .constraints([
            Constraint::Percentage((100 - percent_y) / 2),
            Constraint::Percentage(percent_y),
            Constraint::Percentage((100 - percent_y) / 2),
        ])
        .split(r);
    Layout::default()
        .direction(Direction::Horizontal)
        .constraints([
            Constraint::Percentage((100 - percent_x) / 2),
            Constraint::Percentage(percent_x),
            Constraint::Percentage((100 - percent_x) / 2),
        ])
        .split(popup_layout[1])[1]
}
