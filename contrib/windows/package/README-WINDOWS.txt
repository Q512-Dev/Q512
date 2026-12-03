Q512 for Windows 11 (x64)
=========================

What's in this folder
---------------------
  q512d.exe          Full node (P2P on port 51212, local RPC on 127.0.0.1:51213)
  q512-miner.exe     Solo CPU miner (QuantumX proof of work, RandomX-based)
  q512-wallet.exe    Command-line wallet (create, address, balance, send, ...)
  q512.conf          Node settings used by start-node.bat
  start-node.bat     Starts the node with the settings in q512.conf
  start-miner.bat    Starts the miner (edit PAYOUT first)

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


2. Create a wallet and get your payout commitment
-------------------------------------------------
Open a Command Prompt in this folder (type cmd in the Explorer address bar):

    q512-wallet.exe create --wallet=my.q5w
    q512-wallet.exe address --wallet=my.q5w

"create" asks for a password (typing is hidden). Write it down; there is no
recovery. "address" prints two lines:

    address=q51...                      <- your Q512 address
    ownership_commitment=<64 hex>       <- what the miner pays to

Back up my.q5w somewhere safe (USB stick). Keep the wallet inside your own
user folder so other Windows accounts cannot read it.

Check your balance while the node is running:

    q512-wallet.exe balance --wallet=my.q5w

Mined coins show as "confirmed" first and become "spendable" after they
mature. Run q512-wallet.exe with no arguments for all commands.


3. Run the node
---------------
Edit q512.conf in Notepad if needed: uncomment the addnode line and put in the
seed node or another miner's IP. Then double-click start-node.bat, or run:

    q512d.exe --data-dir=data --p2p-port=51212 --rpc-port=51213 --connect=IP:51212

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
Edit start-miner.bat: set PAYOUT to your ownership_commitment, optionally
THREADS and PRIORITY, then double-click it (the node must be running). Or:

    q512-miner.exe --rpc-host=127.0.0.1 --rpc-port=51213 --threads=8 --payout-commitment=<64 hex>

Each line shows height, threads, hashes and h/s; found blocks print
submit={"result":{"status":"accepted",...}}.

Low priority (keep the PC usable, e.g. on a shared or work laptop)
  start-miner.bat uses PRIORITY=belownormal by default. Use PRIORITY=low for
  the gentlest setting. From a Command Prompt the same thing is:
      start "Q512 miner" /low /b /wait q512-miner.exe --threads=4 --payout-commitment=<64 hex>
  You can also use fewer threads (e.g. --threads=4 on an 8-core laptop) to
  leave cores free and run cooler. Task Manager > Details > right-click
  q512-miner.exe > Set priority also works while it runs.

Threads on an 8-core / 16-thread machine
  Start with --threads=8 (one per physical core) and compare h/s against 16.
  QuantumX is RandomX-based, and RandomX usually gains little from
  hyper-threads once the L3 cache is full.


5. Large pages / huge pages (RandomX memory)
--------------------------------------------
This miner currently runs QuantumX in RandomX "light" mode: one shared 256 MB
cache, no 2 GB dataset and no large pages. So it needs about 256 MB of RAM
plus a little per thread, and the Windows "Lock pages in memory" right does
nothing for it yet.

If a later miner build adds fast mode with large pages, enable them once:
  1. Win+R > secpol.msc > Local Policies > User Rights Assignment >
     "Lock pages in memory" > Add your Windows user.
  2. Sign out and back in (or reboot).
  3. Run the miner "as administrator" the first time.
(On Linux the equivalent is: sudo sysctl -w vm.nr_hugepages=1280.)


6. Running two machines together
--------------------------------
On machine A (seed or first miner) start the node normally. On machine B set
addnode=<A's LAN IP>:51212 in q512.conf, start the node, then the miner.
Blocks found on either machine relay to the other within seconds.
