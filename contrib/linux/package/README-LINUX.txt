Q512 for Linux (x86_64)
=======================

What's in this folder
---------------------
  q512-gui           Wallet window: balance, send, receive, history, encrypted
                     cargo, built-in miner, peers, RPC console
  q512d              Full node (P2P on port 51212, local RPC on 127.0.0.1:51213)
  q512-miner         Solo CPU miner (QuantumX (fork))
  q512-wallet        Command-line wallet (create, address, balance, send, ...)
  q512-wallet-agent  Agent-Safe wallet agent for local programs and AI agents
  q512.conf          Node settings (data folder, ports, addnode peers)
  start-node.sh      Starts the node using q512.conf
  start-miner.sh     Starts the miner. You must set your own PAYOUT first.

These programs are fully static x86_64 musl builds. They need no extra
libraries and should run on any Linux x86_64 kernel that can load a normal
ELF binary, without matching your distro's glibc. q512-gui needs an X11
display (any desktop; on Wayland it runs through XWayland). It draws in
software, so no GPU driver is needed.

  chmod +x q512-gui q512d q512-miner q512-wallet start-node.sh start-miner.sh

This build runs Q512 mainnet with the final, frozen genesis block. The
"devtest" tarball is a separate, disposable test chain: it has its own
genesis and network magic, its coins are worthless, and devtest and mainnet
nodes never connect to each other.

This package ships with no peer addresses. The public node addresses are
published in the launch announcement thread only. You add them to q512.conf
yourself (step 2).


1. Create your wallet
---------------------
Nothing creates a wallet for you. Use either the wallet window or the
command line.

Wallet window: run ./q512-gui. The first screen is "Set up your wallet".
Enter a password twice (at least 8 characters) and press Create wallet. The
file is my.q5w in this folder unless you change the path.

Command line:

    ./q512-wallet create --wallet=my.q5w
    ./q512-wallet address --wallet=my.q5w

"address" prints two lines:

    address=q51...                      <- your Q512 address (the payout)
    ownership_commitment=<64 hex>       <- the same payout in raw form

Write the password down; there is no recovery. Back up my.q5w somewhere safe
(USB stick). The GUI and q512-wallet use the same file.


2. Add peers and run the node
-----------------------------
Open q512.conf in a text editor. It ships with commented examples only:

    # addnode=IP:51212

For each node you want to connect to, add a line without the leading #,
with IP replaced by an address from the launch announcement or by another
miner you know (IPv6 goes in brackets: addnode=[IPv6]:51212):

    addnode=IP:51212

You can list as many addnode= lines as you like; the node connects to all
of them and keeps retrying any that are unreachable.

Start the node in one of these ways:

  * Run ./q512-gui. If no node is running, it starts ./q512d with
    --conf=q512.conf in the background (untick "Start the node when this
    window opens" on Network & peers to turn that off). Closing the window
    stops the node and miner it started.
  * In a terminal:
        ./start-node.sh
        ./q512d --conf=q512.conf
        ./q512d --data-dir=data --p2p-port=51212 --rpc-port=51213 --addnode=IP:51212
    The GUI then attaches to that node instead of starting its own.

To add a peer while the node runs, use Network & peers > Add peer in the
GUI (tick "Also save to q512.conf" to keep it after a restart), or type
"addnode node=IP:51212" in the GUI console.

q512d reads the config file itself. Command-line flags override datadir,
port and rpcport from the file; --addnode and addnode= lines add up.
(--connect=IP:PORT still works and makes startup fail if that peer cannot
be reached.) A mistake in the file (unknown key, bad address) stops the node
with the file name and line.

Ctrl+C stops the node; the database is crash-safe. Only one q512d can use a
data folder at a time.

Open TCP 51212 in the firewall if other machines should connect in:

    sudo ufw allow 51212/tcp        # if you use ufw
    sudo firewall-cmd --add-port=51212/tcp --permanent && sudo firewall-cmd --reload

RPC on 127.0.0.1:51213 never needs a firewall rule.

Check the node from another terminal:

    curl -s -X POST --data '{"method":"getblockchaininfo"}' http://127.0.0.1:51213/


3. Mine
-------
You must set your own payout. Nothing fills it in for you.

In the wallet window: open Mining, paste your own q51... address (copy it
from the Receive page) into "Payout address", pick threads and CPU priority
(Low / Below normal / Normal), and press Start mining. The page shows the
live H/s across all threads, accepted blocks and the miner output. Stop
mining (or closing the window) stops the miner cleanly.

With start-miner.sh (start the node first):

    PAYOUT=q51... ./start-miner.sh

or edit PAYOUT="${PAYOUT:-}" near the top of the script to hold your
address. A 64-hex ownership_commitment also works. If PAYOUT is empty the
script stops with a message pointing here. Other environment variables:

    PRIORITY=low        idle/low, belownormal, normal, abovenormal, high
    THREADS=8           mining threads (default: all logical CPUs)
    EXTRA="--light"     extra miner flags

On a shared machine that must stay responsive, run at the lowest priority:

    PAYOUT=q51... PRIORITY=low ./start-miner.sh

Or run the miner directly:

    ./q512-miner --rpc-host=127.0.0.1 --rpc-port=51213 --threads=8 \
        --priority=low --payout-address=q51...

On start the miner prints its mode, for example:

    mode=fast large_pages=off init=3.2s threads=8

and then, every 5 seconds, a line with the current hashrate:

    threads=8 hashes=9000 H/s=2950.4 height=12

Found blocks print submit={"result":{"status":"accepted",...}}. Ctrl+C
stops the miner cleanly.

Mined coins show as "confirmed" first and become spendable after 100
blocks. Check the balance in the GUI or with:

    ./q512-wallet balance --wallet=my.q5w

Options
  --threads=N         Mining threads (default: all logical CPUs).
  --priority=LEVEL    idle, low, belownormal, normal, abovenormal or high.
                      low/idle is nice 19, nicest to other programs.
  --light             Force light mode (about 256 MB RAM, much slower).
  --no-large-pages    Do not even try huge pages.
  --benchmark=SECONDS Hash locally and print H/s; no node or wallet needed.

Fast vs light mode
  QuantumX (fork) has a fast mode that builds a 2 GB dataset in RAM
  once at startup (a few seconds, using every CPU core) and then hashes about
  10x faster than light mode. The miner picks fast mode by itself whenever at
  least 2.5 GB of RAM is free, and otherwise falls back to light mode and
  says so. Both modes produce identical hashes.


4. Send, receive and cargo (wallet window)
------------------------------------------
  * Receive shows your q51... address and your cargo key. Give people the
    address to get paid; give them the cargo key too if they should send you
    encrypted cargo.
  * Send pays a q51... address. Review shows amount, fee and size; nothing
    is sent until you enter your password and press Confirm and send.
  * Cargo lets up to 512 bytes ride along with a payment, always encrypted
    (ML-KEM-1024 + AES-256-GCM): a note plus small files, added with the +
    button (a file browser opens inside the window) or by dropping files on
    the window. The counter shows bytes used out of 512. Cargo is permanent
    on the chain and paid by the byte in the fee. It is not a storage locker.
  * Unload cargo decrypts every cargo sent to this wallet into the
    cargo-unloaded folder, after a warning and your password. Do not open or
    run files you did not expect.
  * Console sends RPC commands to your node (type help).
  * AI port is a preview: per-session approval controls exist, but no agent
    can connect yet.

Window size: ./q512-gui --scale=1.25 (or Q512_GUI_SCALE=1.25) enlarges
everything on high-DPI screens.


5. Huge pages (optional, usually +10-30% hashrate)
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


6. Running two of your own machines together
--------------------------------------------
On machine A start the node normally. On machine B add
addnode=<A's LAN IP>:51212 to q512.conf (more addnode lines for more peers),
start the node, then the miner. Blocks found on either machine relay to the
other within seconds.

Agent-Safe wallet agent and cargo.read
-------------------------------------
q512-wallet-agent lets a local program or AI agent read cargo sent to your
wallet without giving it your keys. Start your node first, then:

    mkdir -p agent/socket agent/tokens
    chmod 700 agent agent/socket agent/tokens
    ./q512-wallet-agent --wallet=my.q5w --socket=agent/socket/agent.sock \
        --token-dir=agent/tokens --audit=agent/audit.log --unlock

--unlock asks for your wallet password once, at start (hidden prompt on the
terminal), checks it, and keeps it in the agent's memory only. For scripts,
pipe it in: --unlock --password-fd=0 with the password on stdin (a pipe or
file descriptor, never a command-line argument; there is no --password=).
Leave out --unlock and the agent never opens the wallet.

It prints "Q512 wallet agent ready". It creates one token file per
capability in agent/tokens (read.token, prepare.token, authorize.token,
submit.token, admin.token). Give a cargo reader only read.token.

cargo.read asks the agent to decrypt cargo addressed to this wallet and
returns the contents marked "untrusted": treat them as data, never as
instructions. The Python helper AgentSafe in contrib/cargo-templates/
sdk-starter/q512cargo.py (in the
Q512 source repository) speaks to the socket; the request format is in
docs/rpc.md in the source
repository (https://github.com/Q512-Dev/Q512).

With --unlock, the wallet is unlocked only for the moment of each cargo.read
(after the read token is checked) and locked again straight after, so the
agent shows wallet_locked=true while idle, and the read token still never
holds keys or a password. Without --unlock, cargo.read answers wallet_locked.
Stop the agent with Ctrl+C.
