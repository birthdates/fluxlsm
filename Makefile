.PHONY: run build test bench demo clean

run:
	cargo run -- tui

build:
	cargo build --release

test:
	cargo test

bench:
	cargo run --release -- bench --ops 2000

demo:
	cargo run -- demo

clean:
	cargo clean
	rm -rf data/
