Q512 for Windows 11 (x64)
=========================

What's in this folder
---------------------
  q512d.exe          Full node (P2P on port 51212, local RPC on 127.0.0.1:51213)
  q512-miner.exe     Solo CPU miner (QuantumX proof of work, RandomX-based)
  q512-wallet.exe    Command-line wallet (create, address, balance, send, ...)
  q512.conf          Node settings (data folder, ports, addnode peers)
  start-node.bat     Starts the node using q512.conf
  start-miner.bat    Starts the miner (creates my.q5w and payout.txt on first run)

The programs are fully static 64-bit builds. They need no extra DLLs and no
WSL; only standard Windows system libraries are used.

IMPORTANT (pre-launch build): the launch genesis block is not final yet. Until
it is, q512d.exe in this production build prints "mainnet genesis and launch
difficulty are provisional; refusing production-style startup" and exits.
That is expected. The launch download will be rebuilt with the final genesis.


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


2. Create a wallet
------------------
The simplest way is to start the node, then double-click start-miner.bat. On
the first run, if my.q5w is not there, the miner script creates it and asks
for a password (typing is hidden). Write that password down; there is no
recovery. It then prints your q51... address, saves the payout to payout.txt
in this folder, and starts mining to that address. Later runs just read
payout.txt, so you will not be asked for the password again to mine.

You can still do it by hand from a Command Prompt in this folder (type cmd
in the Explorer address bar):

    q512-wallet.exe create --wallet=my.q5w
    q512-wallet.exe address --wallet=my.q5w

"address" prints two lines:

    address=q51...                      <- your Q512 address
    ownership_commitment=<64 hex>       <- what the miner pays to

Back up my.q5w somewhere safe (USB stick). Keep the wallet inside your own
user folder so other Windows accounts cannot read it. payout.txt is only a
shortcut for the miner; it cannot replace a backup of my.q5w.

To mine to a different wallet, set PAYOUT in start-miner.bat to that
wallet's 64-hex ownership_commitment. A value there always wins over
payout.txt.

Check your balance while the node is running:

    q512-wallet.exe balance --wallet=my.q5w

Mined coins show as "confirmed" first and become "spendable" after they
mature. Run q512-wallet.exe with no arguments for all commands.


3. Run the node
---------------
Edit q512.conf in Notepad: uncomment the addnode line(s) and put in the seed
node and/or other miners' addresses. You can list as many addnode= lines as you
like; the node connects to all of them and keeps retrying any that are
unreachable. Then double-click start-node.bat, or run:

    q512d.exe --conf=q512.conf
    q512d.exe --data-dir=data --p2p-port=51212 --rpc-port=51213 --addnode=IP:51212 --addnode=IP2:51212

q512d.exe reads the config file itself. Without --conf it uses q512.conf in
the data folder. Command-line flags override datadir, port and rpcport from
the file; --addnode and addnode= lines add up. (--connect=IP:PORT still
works and makes startup fail if that peer cannot be reached.) A mistake in the
file (unknown key, bad address) stops the node with the file name and line.

Leave that window open. Close it (or press Ctrl+C) to stop the node; the
database is crash-safe. Note: the data folder's data.mdb shows as 1 GB right
away on Windows. That is the database's reserved map size, not chain data.

Only one q512d can use a data folder at a time; a second copy prints
"failed to open LMDB". A port already in use prints "failed to start P2P
listener".

Check the node from another window (PowerShell):

    Invoke-RestMethod -Method Post -Uri http://127.0.0.1:51213/ -Body '{"method":"getblockchaininfo"}'


4. Mine
-------
Start the node first, then double-click start-miner.bat. You do not have to
edit PAYOUT first. On the first run the script creates my.q5w if needed,
prints your q51... address, writes payout.txt, and reminds you to back up
the wallet. Optional settings in the script are THREADS, PRIORITY and EXTRA.
To override the payout by hand, set PAYOUT to a 64-hex ownership_commitment.

Or run the miner directly:

    q512-miner.exe --rpc-host=127.0.0.1 --rpc-port=51213 --threads=8 --payout-commitment=<64 hex>

On start the miner prints its mode, for example:

    mode=fast large_pages=off init=3.2s threads=8

and then, every 5 seconds, a line with the current hashrate:

    threads=8 hashes=9000 H/s=2950.4 height=12

That line keeps counting across blocks, so it still appears when blocks
are found faster than once every 5 seconds. Found blocks print
submit={"result":{"status":"accepted",...}}. Press Ctrl+C in the miner
window to stop it cleanly.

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
  QuantumX (RandomX-based) has a fast mode that builds a 2 GB dataset in RAM
  once at startup (a few seconds, using every CPU core) and then hashes about
  10x faster than light mode. The miner picks fast mode by itself whenever at
  least 2.5 GB of RAM is free, and otherwise falls back to light mode and
  says so. Both modes produce identical hashes, so blocks are valid either
  way. The 98 GB Dells will always run fast mode.

Low priority (keep the PC usable, e.g. on a shared or work laptop)
  start-miner.bat uses PRIORITY=belownormal by default. Use PRIORITY=low for
  the gentlest setting (Windows idle priority). The script passes this to
  the miner as --priority, so Ctrl+C in that window still stops it. From a
  Command Prompt the same thing is:
      q512-miner.exe --priority=low --threads=4 --payout-commitment=<64 hex>
  You can also use fewer threads (e.g. --threads=4 on an 8-core laptop) to
  leave cores free and run cooler. Task Manager > Details > right-click
  q512-miner.exe > Set priority also works while it runs.

Threads on an 8-core / 16-thread machine
  Start with --threads=8 (one per physical core) and compare H/s against 16
  with --benchmark. RandomX usually gains little from hyper-threads.


5. Large pages (optional, usually +10-30% hashrate)
---------------------------------------------------
The miner tries large pages on its own for the 2 GB dataset and falls back to
normal pages if Windows says no. The startup line shows large_pages=on or off.
To allow them on Windows (once):
  1. Win+R > secpol.msc > Local Policies > User Rights Assignment >
     "Lock pages in memory" > Add your Windows user.
     (Windows Home has no secpol.msc; use "Local Group Policy" alternatives or
     just skip large pages.)
  2. Sign out and back in (or reboot) so the right takes effect.
  3. Start the miner again. If it still says large_pages=off, run it once as
     administrator; memory can also be too fragmented to find 2 GB of
     contiguous large pages until a reboot.
On Linux the equivalent is: sudo sysctl -w vm.nr_hugepages=1280
Use --no-large-pages to skip the attempt.


6. Running two machines together
--------------------------------
On machine A (seed or first miner) start the node normally. On machine B set
addnode=<A's LAN IP>:51212 in q512.conf (add more addnode lines for more
peers), start the node, then the miner.
Blocks found on either machine relay to the other within seconds.
