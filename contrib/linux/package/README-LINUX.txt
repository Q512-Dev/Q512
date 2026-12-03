Q512 for Linux (x86_64)
=======================

What's in this folder
---------------------
  q512d              Full node (P2P on port 51212, local RPC on 127.0.0.1:51213)
  q512-miner         Solo CPU miner (QuantumX proof of work, RandomX-based)
  q512-wallet        Command-line wallet (create, address, balance, send, ...)
  q512.conf          Node settings (data folder, ports, addnode peers)
  start-node.sh      Starts the node using q512.conf
  start-miner.sh     Starts the miner (creates my.q5w and payout.txt on first run)

These programs are fully static x86_64 musl builds. They need no extra
libraries and should run on any Linux x86_64 kernel that can load a normal
ELF binary (typical desktops and servers from the last decade), without
matching your distro's glibc.

  chmod +x q512d q512-miner q512-wallet start-node.sh start-miner.sh

IMPORTANT (pre-launch build): the launch genesis block is not final yet.
Until it is, the production q512d prints "mainnet genesis and launch
difficulty are provisional; refusing production-style startup" and exits.
That is expected. The launch download will be rebuilt with the final genesis.
The "devtest" tarball is a disposable test chain only.


1. Create a wallet
------------------
The simplest way is to start the node, then run ./start-miner.sh. On the
first run, if my.q5w is not there, the miner script creates it and asks for
a password (typing is hidden). Write that password down; there is no
recovery. It then prints your q51... address, saves the payout to payout.txt
in this folder, and starts mining to that address. Later runs just read
payout.txt, so you will not be asked for the password again to mine.

You can still do it by hand:

    ./q512-wallet create --wallet=my.q5w
    ./q512-wallet address --wallet=my.q5w

"address" prints two lines:

    address=q51...                      <- your Q512 address
    ownership_commitment=<64 hex>       <- what the miner pays to

Back up my.q5w somewhere safe (USB stick). payout.txt is only a shortcut
for the miner; it cannot replace a backup of my.q5w.

To mine to a different wallet, set PAYOUT to that wallet's 64-hex
ownership_commitment (in the environment or by editing start-miner.sh).
A PAYOUT value always wins over payout.txt.

Check your balance while the node is running:

    ./q512-wallet balance --wallet=my.q5w

Mined coins show as "confirmed" first and become "spendable" after they
mature. Run ./q512-wallet with no arguments for all commands.


2. Run the node
---------------
Edit q512.conf: uncomment the addnode line(s) and put in the seed node
and/or other miners' addresses. You can list as many addnode= lines as you
like; the node connects to all of them and keeps retrying any that are
unreachable. Then:

    ./start-node.sh
    ./q512d --conf=q512.conf
    ./q512d --data-dir=data --p2p-port=51212 --rpc-port=51213 --addnode=IP:51212

q512d reads the config file itself. Without --conf it uses q512.conf in
the data folder. Command-line flags override datadir, port and rpcport from
the file; --addnode and addnode= lines add up. (--connect=IP:PORT still
works and makes startup fail if that peer cannot be reached.)

Leave that terminal open. Ctrl+C stops the node; the database is crash-safe.
Only one q512d can use a data folder at a time.

Open TCP 51212 in the firewall if other machines should connect in:

    sudo ufw allow 51212/tcp        # if you use ufw
    sudo firewall-cmd --add-port=51212/tcp --permanent && sudo firewall-cmd --reload

RPC on 127.0.0.1:51213 never needs a firewall rule.

Check the node from another terminal:

    curl -s -X POST --data '{"method":"getblockchaininfo"}' http://127.0.0.1:51213/


3. Mine
-------
Start the node first, then:

    ./start-miner.sh

You do not have to edit PAYOUT first. On the first run the script creates
my.q5w if needed, prints your q51... address, writes payout.txt, and
reminds you to back up the wallet. Optional environment variables:

    PAYOUT=<64 hex>     override the payout (always wins over payout.txt)
    PRIORITY=low        idle/low, belownormal, normal, abovenormal, high
    THREADS=8           mining threads (default: all logical CPUs)
    EXTRA="--light"     extra miner flags
    WALLET=my.q5w       wallet file name

On a shared machine (for example an AI workstation that must stay
responsive), run at the lowest CPU priority:

    PRIORITY=low ./start-miner.sh

That uses nice -n 19 and --priority=low. Ctrl+C in that terminal stops
the miner cleanly.

Or run the miner directly:

    ./q512-miner --rpc-host=127.0.0.1 --rpc-port=51213 --threads=8 \
        --priority=low --payout-commitment=<64 hex>

On start the miner prints its mode, for example:

    mode=fast large_pages=off init=3.2s threads=8

and then, every 5 seconds, a line with the current hashrate:

    threads=8 hashes=9000 H/s=2950.4 height=12

That line keeps counting across blocks, so it still appears when blocks
are found faster than once every 5 seconds. Found blocks print
submit={"result":{"status":"accepted",...}}.

Options
  --threads=N         Mining threads (default: all logical CPUs).
  --priority=LEVEL    idle, low, belownormal, normal, abovenormal or high.
                      low/idle is nice 19, nicest to other programs.
  --light             Force light mode (about 256 MB RAM, much slower).
  --no-large-pages    Do not even try huge pages.
  --benchmark=SECONDS Hash locally and print H/s; no node or wallet needed.

Fast vs light mode
  QuantumX (RandomX-based) has a fast mode that builds a 2 GB dataset in RAM
  once at startup (a few seconds, using every CPU core) and then hashes about
  10x faster than light mode. The miner picks fast mode by itself whenever at
  least 2.5 GB of RAM is free, and otherwise falls back to light mode and
  says so. Both modes produce identical hashes. A 16 GB machine will run
  fast mode as long as enough RAM is free; a 98 GB machine always will.


4. Huge pages (optional, usually +10-30% hashrate)
--------------------------------------------------
The miner tries 2 MB huge pages on its own for the 2 GB dataset and falls
back to normal pages if the kernel has none. The startup line shows
large_pages=on or off.

To allow them (about 1280 pages of 2 MB, ~2.5 GB):

    sudo sysctl -w vm.nr_hugepages=1280
    grep HugePages /proc/meminfo

To make that permanent:

    echo vm.nr_hugepages=1280 | sudo tee /etc/sysctl.d/99-q512-hugepages.conf
    sudo sysctl --system

If it still says large_pages=off, the machine may be too fragmented to find
2 GB of contiguous huge pages until a reboot. Use --no-large-pages to skip
the attempt.


5. Running two machines together
--------------------------------
On machine A (seed or first miner) start the node normally. On machine B set
addnode=<A's LAN IP>:51212 in q512.conf (add more addnode lines for more
peers), start the node, then the miner. Blocks found on either machine
relay to the other within seconds.
