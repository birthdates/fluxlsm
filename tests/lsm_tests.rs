use fluxlsm::cluster::ClusterMesh;
use fluxlsm::config::CompactionPolicy;
use fluxlsm::lsm::LsmEngine;
use tempfile::TempDir;

#[test]
fn lsm_put_get_delete_and_flush() {
    let dir = TempDir::new().unwrap();
    let mut engine = LsmEngine::open("n1", dir.path(), 512, 3, 4, CompactionPolicy::Leveled).unwrap();

    for i in 0..40 {
        engine
            .put(format!("user:{i:03}"), format!("value-{i}-payload"))
            .unwrap();
    }
    assert!(engine.sstable_count() >= 1);
    assert_eq!(engine.get("user:005").unwrap().as_deref(), Some("value-5-payload"));
    assert_eq!(engine.get("user:039").unwrap().as_deref(), Some("value-39-payload"));

    engine.delete("user:005").unwrap();
    assert_eq!(engine.get("user:005").unwrap(), None);
}

#[test]
fn lsm_wal_crash_recovery() {
    let dir = TempDir::new().unwrap();
    {
        let mut engine = LsmEngine::open("n1", dir.path(), 64 * 1024, 4, 4, CompactionPolicy::Leveled).unwrap();
        engine.put("alpha", "one").unwrap();
        engine.put("beta", "two").unwrap();
        engine.delete("alpha").unwrap();
    }
    let mut recovered = LsmEngine::open("n1", dir.path(), 64 * 1024, 4, 4, CompactionPolicy::Leveled).unwrap();
    assert_eq!(recovered.get("alpha").unwrap(), None);
    assert_eq!(recovered.get("beta").unwrap().as_deref(), Some("two"));
}

#[test]
fn lsm_undo_redo() {
    let dir = TempDir::new().unwrap();
    let mut engine = LsmEngine::open("n1", dir.path(), 8192, 4, 4, CompactionPolicy::Leveled).unwrap();
    engine.put("k", "v1").unwrap();
    engine.put("k", "v2").unwrap();
    assert_eq!(engine.get("k").unwrap().as_deref(), Some("v2"));
    engine.undo().unwrap();
    assert_eq!(engine.get("k").unwrap().as_deref(), Some("v1"));
    engine.redo().unwrap();
    assert_eq!(engine.get("k").unwrap().as_deref(), Some("v2"));
}

#[test]
fn cluster_partition_and_merkle_anti_entropy_sync() {
    let dir = TempDir::new().unwrap();
    let mut mesh = ClusterMesh::open_demo(dir.path(), 1024, CompactionPolicy::Leveled).unwrap();

    mesh.put_replicated("shared:1", "hello").unwrap();
    assert_eq!(mesh.nodes[1].get("shared:1").unwrap().as_deref(), Some("hello"));

    // Partition node-b and write a new key to node-a
    mesh.toggle_partition(1);
    mesh.put_replicated("only:a", "diverged").unwrap();
    assert_eq!(mesh.nodes[1].get("only:a").unwrap(), None);
    assert_ne!(mesh.nodes[0].merkle_digest(), mesh.nodes[1].merkle_digest());

    // Heal and run anti-entropy sync
    mesh.toggle_partition(1);
    let repaired = mesh.anti_entropy_sync().unwrap();
    assert!(repaired >= 1);
    assert_eq!(mesh.nodes[1].get("only:a").unwrap().as_deref(), Some("diverged"));
    assert_eq!(mesh.nodes[0].merkle_digest(), mesh.nodes[1].merkle_digest());
}
