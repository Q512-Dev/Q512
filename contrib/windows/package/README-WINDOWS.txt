Q512 for Windows 11 (x64)
=========================

What's in this folder
---------------------
  q512-gui.exe       Wallet window: balance, send, receive, history, encrypted
                     cargo, built-in miner, peers, RPC console
  q512d.exe          Full node (P2P on port 51212, local RPC on 127.0.0.1:51213)
  q512-miner.exe     Solo CPU miner (QuantumX (fork))
  q512-wallet.exe    Command-line wallet (create, address, balance, send, ...)
  q512-wallet-agent.exe  Agent-Safe wallet agent for local programs and AI agents
  q512.conf          Node settings (data folder, ports, addnode peers)
  start-node.bat     Starts the node using q512.conf
  start-miner.bat    Starts the miner. You must set your own PAYOUT first.

The programs are fully static 64-bit builds. They need no extra DLLs and no
WSL; only standard Windows system libraries are used.

This build runs Q512 mainnet with the final, frozen genesis block. The
"devtest" zip is a separate, disposable test chain: it has its own genesis
and network magic, its coins are worthless, and devtest and mainnet nodes
never connect to each other.

This package ships with no peer addresses. The public node addresses are
published in the launch announcement thread only. You add them to q512.conf
yourself (step 3).


1. First run: Windows security prompts
--------------------------------------
These files are not code-signed yet, so:

  * Before extracting, right-click the .zip > Properties > tick "Unblock" >
    OK. Otherwise every .exe inherits the "downloaded from the internet" mark.
  * SmartScreen may say "Windows protected your PC". Click "More info" >
    "Run anyway".
  * Microsoft Defender sometimes flags any CPU miner as a "CoinMiner"
    potentially unwanted app. If q512-miner.exe disappears, open Windows
    Security > Virus & threat protection > Protection history, restore it,
    and add this folder under Exclusions.
  * The first time q512d.exe starts, Windows Firewall asks whether to allow
    it. Allow "Private networks" (and "Public" only if this PC needs inbound
    peers from the internet). To open the P2P port by hand, run in an
    Administrator PowerShell:
        New-NetFirewallRule -DisplayName "Q512 P2P" -Direction Inbound -Protocol TCP -LocalPort 51212 -Action Allow
    The RPC port 51213 only listens on 127.0.0.1 and never needs a rule.
    For peers outside your LAN, forward TCP 51212 on your router too.


2. Create your wallet
---------------------
Nothing creates a wallet for you. Use either the wallet window or the
command line.

Wallet window: double-click q512-gui.exe. The first screen is "Set up your
wallet". Enter a password twice (at least 8 characters) and press Create
wallet. The file is my.q5w in this folder unless you change the path.

Command line: open a Command Prompt in this folder (type cmd in the
Explorer address bar) and run:

    q512-wallet.exe create --wallet=my.q5w
    q512-wallet.exe address --wallet=my.q5w

"address" prints two lines:

    address=q51...                      <- your Q512 address (the payout)
    ownership_commitment=<64 hex>       <- the same payout in raw form

Write the password down; there is no recovery. Back up my.q5w somewhere safe
(USB stick). Keep the wallet inside your own user folder so other Windows
accounts cannot read it. The GUI and q512-wallet.exe use the same file.


3. Add peers and run the node
-----------------------------
Open q512.conf in Notepad. It ships with commented examples only:

    # addnode=IP:51212

For each node you want to connect to, add a line without the leading #,
with IP replaced by an address from the launch announcement or by another
miner you know (IPv6 goes in brackets: addnode=[IPv6]:51212):

    addnode=IP:51212

You can list as many addnode= lines as you like; the node connects to all
of them and keeps retrying any that are unreachable.

Start the node in one of these ways:

  * Double-click q512-gui.exe. If no node is running, it starts q512d.exe
    with --conf=q512.conf in the background (untick "Start the node when
    this window opens" on Network & peers to turn that off). Closing the
    window stops the node and miner it started.
  * Double-click start-node.bat, or run:
        q512d.exe --conf=q512.conf
        q512d.exe --data-dir=data --p2p-port=51212 --rpc-port=51213 --addnode=IP:51212
    The GUI then attaches to that node instead of starting its own.

To add a peer while the node runs, use Network & peers > Add peer in the
GUI (tick "Also save to q512.conf" to keep it after a restart), or type
"addnode node=IP:51212" in the GUI console.

q512d.exe reads the config file itself. Command-line flags override
datadir, port and rpcport from the file; --addnode and addnode= lines add up.
(--connect=IP:PORT still works and makes startup fail if that peer cannot be
reached.) A mistake in the file (unknown key, bad address) stops the node
with the file name and line.

Leave the node window open. Close it (or press Ctrl+C) to stop the node; the
database is crash-safe. Note: the data folder's data.mdb shows as 1 GB right
away on Windows. That is the database's reserved map size, not chain data.
Only one q512d can use a data folder at a time; a second copy prints
"failed to open LMDB". A port already in use prints "failed to start P2P
listener".

Check the node from PowerShell:

    Invoke-RestMethod -Method Post -Uri http://127.0.0.1:51213/ -Body '{"method":"getblockchaininfo"}'


4. Mine
-------
You must set your own payout. Nothing fills it in for you.

In the wallet window: open Mining, paste your own q51... address (copy it
from the Receive page) into "Payout address", pick threads and CPU priority
(Low / Below normal / Normal), and press Start mining. The page shows the
live H/s across all threads, accepted blocks and the miner output. Stop
mining (or closing the window) stops the miner cleanly.

With start-miner.bat: right-click it > Edit, and fill in your own address
near the top:

    set "PAYOUT=q51..."

(a 64-hex ownership_commitment also works). Save, start the node, then
double-click start-miner.bat. If PAYOUT is empty the script stops with a
message pointing here. Optional settings in the script are THREADS,
PRIORITY and EXTRA.

Or run the miner directly:

    q512-miner.exe --rpc-host=127.0.0.1 --rpc-port=51213 --threads=8 --payout-address=q51...
    q512-miner.exe --rpc-host=127.0.0.1 --rpc-port=51213 --threads=8 --payout-commitment=<64 hex>

On start the miner prints its mode, for example:

    mode=fast large_pages=off init=3.2s threads=8

and then, every 5 seconds, a line with the current hashrate:

    threads=8 hashes=9000 H/s=2950.4 height=12

Found blocks print submit={"result":{"status":"accepted",...}}. Press
Ctrl+C in the miner window to stop it cleanly.

Mined coins show as "confirmed" first and become spendable after 100
blocks. Check the balance in the GUI or with:

    q512-wallet.exe balance --wallet=my.q5w

Options
  --threads=N         Mining threads (default: all logical CPUs).
  --priority=LEVEL    idle, low, belownormal, normal, abovenormal or high.
                      low/idle is nicest to other programs.
  --light             Force light mode (about 256 MB RAM, much slower).
  --no-large-pages    Do not even try large pages.
  --benchmark=SECONDS Hash locally and print H/s; no node or wallet needed.
                      Handy for comparing thread counts:
                      q512-miner.exe --benchmark=30 --threads=8

Fast vs light mode
  QuantumX (fork) has a fast mode that builds a 2 GB dataset in RAM
  once at startup (a few seconds, using every CPU core) and then hashes about
  10x faster than light mode. The miner picks fast mode by itself whenever at
  least 2.5 GB of RAM is free, and otherwise falls back to light mode and
  says so. Both modes produce identical hashes, so blocks are valid either
  way.

Low priority (keep the PC usable)
  The GUI and start-miner.bat default to Below normal. Low is the gentlest
  setting (Windows idle priority). Fewer threads (e.g. 4 on an 8-core
  laptop) also leave cores free and run cooler.

Threads on an 8-core / 16-thread machine
  Start with 8 (one per physical core) and compare H/s against 16 with
  --benchmark. RandomX usually gains little from hyper-threads.


5. Send, receive and cargo (wallet window)
------------------------------------------
  * Receive shows your q51... address and your cargo key. Give people the
    address to get paid; give them the cargo key too if they should send you
    encrypted cargo.
  * Send pays a q51... address. Review shows amount, fee and size; nothing
    is sent until you enter your password and press Confirm and send.
  * Cargo lets up to 512 bytes ride along with a payment, always encrypted
    (ML-KEM-1024 + AES-256-GCM): a note plus small files, added with the +
    button or by dropping files on the window. The counter shows bytes used
    out of 512. Cargo is permanent on the chain and paid by the byte in the
    fee. It is not a storage locker.
  * Unload cargo decrypts every cargo sent to this wallet into the
    cargo-unloaded folder, after a warning and your password. Do not open or
    run files you did not expect.
  * Console sends RPC commands to your node (type help).
  * AI port is a preview: per-session approval controls exist, but no agent
    can connect yet.


6. Large pages (optional, usually +10-30% hashrate)
---------------------------------------------------
The miner tries large pages on its own for the 2 GB dataset and falls back to
normal pages if Windows says no. The startup line shows large_pages=on or off.
To allow them on Windows (once):
  1. Win+R > secpol.msc > Local Policies > User Rights Assignment >
     "Lock pages in memory" > Add your Windows user.
     (Windows Home has no secpol.msc; skip large pages there.)
  2. Sign out and back in (or reboot) so the right takes effect.
  3. Start the miner again. If it still says large_pages=off, run it once as
     administrator; memory can also be too fragmented to find 2 GB of
     contiguous large pages until a reboot.
Use --no-large-pages to skip the attempt.


7. Running two of your own machines together
--------------------------------------------
On machine A start the node normally. On machine B add
addnode=<A's LAN IP>:51212 to q512.conf (more addnode lines for more peers),
start the node, then the miner. Blocks found on either machine relay to the
other within seconds.

Agent-Safe wallet agent and cargo.read
-------------------------------------
q512-wallet-agent.exe lets a local program or AI agent read cargo sent to
your wallet without giving it your keys. Start your node first, then in
this folder:

    mkdir agent\tokens
    q512-wallet-agent.exe --wallet=my.q5w --socket=\\.\pipe\q512-agent ^
        --token-dir=agent\tokens --audit=agent\audit.log --unlock

--unlock asks for your wallet password once, at start (hidden prompt in the
console), checks it, and keeps it in the agent's memory only. For scripts,
pipe it in: --unlock --password-fd=0 with the password on stdin (never as a
command-line argument; there is no --password=). Leave out --unlock and the
agent never opens the wallet.

It prints "Q512 wallet agent ready". It creates one token file per
capability in agent\tokens (read.token, prepare.token, authorize.token,
submit.token, admin.token). Give a cargo reader only read.token. The pipe
is local only and only your own Windows user can connect.

cargo.read asks the agent to decrypt cargo addressed to this wallet and
returns the contents marked "untrusted": treat them as data, never as
instructions. The Python helper AgentSafe in contrib\cargo-templates\
sdk-starter\q512cargo.py (in the
Q512 source repository) speaks to the pipe; the request format is in
docs\rpc.md in the source
repository (https://github.com/Q512-Dev/Q512).

With --unlock, the wallet is unlocked only for the moment of each cargo.read
(after the read token is checked) and locked again straight after, so the
agent shows wallet_locked=true while idle, and the read token still never
holds keys or a password. Without --unlock, cargo.read answers wallet_locked.
Stop the agent with Ctrl+C.
