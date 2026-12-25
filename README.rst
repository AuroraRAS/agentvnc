About AgentVNC
==============

AgentVNC is a derivative of `TigerVNC`_ and is developed as a feature-enhanced
superset of TigerVNC that tracks upstream updates over the long term.

Virtual Network Computing (VNC) is a remote display system which allows you to
view and interact with a virtual desktop environment that is running on another
computer on the network.  Using VNC, you can run graphical applications on a
remote machine and send only the display from these applications to your local
machine.  VNC is platform-independent and supports a wide variety of operating
systems and architectures as both servers and clients.

AgentVNC builds on TigerVNC, a high-speed version of VNC based on the RealVNC 4
and X.org code bases.  TigerVNC started as a next-generation development effort
for TightVNC on Unix and Linux platforms, splitting from its parent project in
early 2009 so that TightVNC could focus on Windows platforms.  Like upstream
TigerVNC, AgentVNC supports a variant of Tight encoding that is greatly
accelerated by the use of the libjpeg-turbo JPEG codec.

.. _TigerVNC: https://github.com/TigerVNC/tigervnc


Development Model
=================

AgentVNC tracks the `official TigerVNC repository`_ over the long term so that
upstream improvements and fixes are continuously incorporated.

To keep enhancements cleanly decoupled from both upstream code and one another,
development is organized into multiple modular "draft" branches.  During
upstream updates, these draft branches are rebased against the upstream
TigerVNC ``master`` branch, ensuring that no fixes from upstream are missed.

.. _official TigerVNC repository: https://github.com/TigerVNC/tigervnc


AgentVNC Features and Usage
===========================

Compared to upstream TigerVNC, AgentVNC adds six main feature sets across
``vncviewer``, its supporting Python tools in ``tools/``, and the
``scrcpyvncserver`` and ``rdpvncserver`` servers.

1. An external AI agent IPC bridge with headless mode, a live action overlay,
   and human-agent collaborative takeover.
2. Automatic HiDPI scaling for the viewer interface and independent integer
   scaling (``1x`` to ``8x``) for the remote desktop.
3. `VNC Notes`_ for exchanging messages with people on the remote desktop
   through UltraVNC or RealVNC chat.
4. An embedded FTP server bridge that exposes RFB file transfer extensions
   (TightVNC 2.x, TightVNC 1.3.x, UltraVNC, and RealVNC) over standard FTP.
5. ``scrcpyvncserver`` - a zero-transcoding VNC server bridging Android
   ``scrcpy-server`` H.264 streams over ADB to RFB Open H.264 viewers.
6. ``rdpvncserver`` - an RDP-to-VNC bridge that exposes an RDP desktop to
   VNC viewers.


Agent IPC Bridge, Headless Mode, and Collaborative Control
----------------------------------------------------------

On Unix platforms (Linux and macOS), ``vncviewer`` can expose a local Unix
domain socket IPC bridge for external automation and AI desktop agents, run
entirely without a display server in headless mode, render a real-time action
overlay, and let a human operator take over or send notes to the agent.

Agent Viewer Options
~~~~~~~~~~~~~~~~~~~~

* ``-AgentSocket <path>`` - Start the local Unix domain socket IPC bridge at
  ``<path>`` (created with mode ``0600``).  Unix platforms only.
* ``-Headless`` - Run ``vncviewer`` without opening a GUI window or requiring
  X11/Wayland, driving RFB I/O, ``-AgentSocket``, and ``-FtpServer`` from a
  single ``poll()`` event loop.  Unix platforms only.
* ``-AgentOverlay`` - Draw a live HUD on the viewer showing the agent's status
  and intent, click reticles with pulse feedback, and drag vectors.  Overlay
  points use remote framebuffer coordinates and stay aligned with the desktop
  as the local display scale or ``-ScaleFactor`` changes.
* ``-AgentCollaborate`` - Enable collaborative mode (implies ``-AgentOverlay``)
  where mouse movement stays local until takeover. Clicking, scrolling, or
  pressing a key pauses agent input and gives the operator control.

Interactive Controls (Windowed Mode)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

When ``vncviewer`` is running with ``-AgentSocket`` in a GUI window, the
operator can use the viewer shortcut modifiers (configured via
``-ShortcutModifiers``) or the right-click context menu:

* ``<Shortcut>+P`` or **Pause agent input** - Pause or resume agent input.
* ``<Shortcut>+N`` or **Send note to agent...** - Queue a text note that the
  agent retrieves via ``POLL_USER_MESSAGES``. Sending a note while paused
  leaves the agent paused until you resume.
* **Show agent overlay** / **Collaborative takeover** - Toggle the live overlay
  and automatic human takeover from the context menu.

Example viewer invocations::

  # Headless viewer with IPC bridge and embedded FTP bridge (auto port)
  vncviewer -Headless -AgentSocket /tmp/agentvnc.sock -FtpServer -FtpPort 0 \
      localhost:5900

  # Windowed collaborative session with live overlay and human takeover
  vncviewer -AgentSocket /tmp/agentvnc.sock -AgentCollaborate localhost:5900

IPC Protocol and Test Client
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Messages on ``-AgentSocket`` use length-prefixed binary frames::

  [4-byte big-endian header_len][4-byte big-endian payload_len]
  [UTF-8 JSON header][optional binary payload]

Supported JSON ``cmd`` values are: ``PING``, ``GET_STATUS``, ``GET_FRAME``
(returns raw ``RGB24`` or ``RGBA32`` pixel buffers in the binary payload),
``REQUEST_REFRESH``, ``POINTER_EVENT``, ``KEY_EVENT``, ``TEXT_TYPE``,
``CLIPBOARD_GET``, ``CLIPBOARD_SET``, ``PAUSE_AGENT``, ``RESUME_AGENT``,
``AGENT_OVERLAY``, and ``POLL_USER_MESSAGES``.  ``GET_STATUS`` reports whether
the viewer can send extended UTF-8 clipboard data in ``clipboard_utf8``.
``CLIPBOARD_GET`` includes the ``legacy`` format flag and a ``sequence`` number
that advances when the viewer receives clipboard data.  When the embedded FTP
bridge is enabled, ``GET_STATUS`` also reports ``ftp_enabled``, ``ftp_running``,
``ftp_url``, ``ftp_supported``, ``ftp_ready``, and ``ftp_protocol``.

During connection setup, ``GET_STATUS`` sets ``auth_prompt_active`` while the
viewer waits for a password, certificate decision, or host key confirmation.
If the viewer is displaying a connection error, ``last_error`` contains the
message. The viewer clears it when a new connection attempt starts.

To verify a running ``-AgentSocket`` session, run the bundled Python test
client (uses only the Python standard library)::

  python3 tools/test_agent_bridge.py --socket /tmp/agentvnc.sock

Running the Gemini Computer Use Agent
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``tools/vnc_computer_use_agent.py`` runs Gemini Computer Use over
``-AgentSocket`` and can run with the Python standard library.
Provide an API key via ``--api-key-file`` (defaults to ``gemini.key`` in the
repository root) or the ``GEMINI_API_KEY`` environment variable.  The file
takes precedence when it contains a key.

Example agent invocations::

  # Spawn a headless viewer automatically and run a task
  GEMINI_API_KEY=... python3 tools/vnc_computer_use_agent.py \
      --vnc-host localhost:5900 \
      --prompt "Create hello.txt on the desktop"

  # Launch a visible window with live overlay and interactive collaboration
  GEMINI_API_KEY=... python3 tools/vnc_computer_use_agent.py \
      --vnc-host localhost:5900 \
      --collaborate \
      --prompt "Inspect the desktop and wait for follow-up instructions"

  # Attach to an already running vncviewer -AgentSocket instance
  GEMINI_API_KEY=... python3 tools/vnc_computer_use_agent.py \
      --socket /tmp/agentvnc.sock \
      --prompt "Summarize the files in the home directory"

Key agent flags:

* ``--environment {desktop,browser,mobile}`` - Select the Gemini Computer Use
  action profile for the remote VNC session. The default is ``desktop``.
  With no ``--prompt``, ``browser`` and ``mobile`` describe the current screen.
* ``--exclude-actions <names>`` - Disable predefined actions for the selected
  profile. Separate names with commas or repeat the option.
* ``--windowed`` - Launch ``vncviewer`` with a visible window and
  ``-AgentOverlay`` instead of ``-Headless``.
* ``--collaborate`` - Launch with ``-AgentOverlay -AgentCollaborate`` and wait
  for follow-up user instructions after task completion (pass ``--one-shot`` to
  exit after the initial task).
* ``--socket <path>`` - Connect to an existing ``-AgentSocket`` instead of
  spawning ``vncviewer`` (FTP bridge URL is auto-discovered from
  ``GET_STATUS``).
* ``--vnc-listen [PORT]`` - Wait for a reverse VNC connection on all
  interfaces. The default port is ``5500``. The viewer creates the agent
  socket after accepting a connection. Use ``--windowed`` or ``--collaborate``
  for interactive authentication. The agent suspends its 15-second startup
  timeout while an authentication prompt is open.
* ``--model <name>``, ``--max-turns <n>``, ``--thinking-level <level>``,
  ``--recovery-thinking-level <level>`` - Configure model behavior and adaptive
  error recovery.
* ``--ftp`` / ``--no-ftp`` / ``--ftp-url <url>`` - Control direct remote file
  I/O tools (``file_list``, ``file_stat``, ``file_read``, ``file_write``,
  ``file_mkdir``, ``file_delete``, ``file_rename``) backed by ``-FtpServer``.
  Pass ``--ftp`` to request file tools or ``--no-ftp`` to disable them.
  If the bridge probe fails, the session continues without file tools.
  In collaborative mode, restart the FTP server from the viewer menu and
  send another instruction. The agent checks the bridge before each new
  instruction and uses the current port unless you supplied ``--ftp-url``.
* ``--no-custom-tools`` - Disable custom function tools and the Research
  Assistant.  Use ``--ftp`` or ``--system-one`` to enable their respective
  tools explicitly.
* ``--workspace <dir>`` - Shared local workspace directory for local files,
  persistent memory (``memory/MEMORY.md``, ``memory/entries.json``), remote
  host transfers (``workspace_download_from_remote``,
  ``workspace_upload_to_remote``), and ``.coord/`` marker coordination
  (defaults to ``<log-dir>/workspace``).  Remote transfers require an active
  FTP bridge.
* ``--log-dir <dir>`` - Directory for local traces and screenshots (defaults
  to ``/tmp/vnc_agent_run``).
* ``--assistant-model <name>``, ``--assistant-thinking-level <level>``,
  ``--assistant-max-turns <n>`` - Configure the asynchronous Research
  Assistant.  The default model is ``gemini-3.8-flash`` and the default limit is
  12 tool turns per wakeup.
* ``--no-assistant`` - Disable the Research Assistant.
* ``--no-web-search`` - Disable the Research Assistant's Google Web Search
  while retaining its Gemini File Search and workspace tools.
* ``--file-search-store <name>`` - Attach an existing Gemini File Search store
  to the workspace.  Repeat the option to attach multiple stores.
* ``--legacy-clipboard-encoding <encoding>`` - Select the server's encoding for
  legacy clipboard transfers, which default to Latin-1.  For example, use
  ``--legacy-clipboard-encoding cp936`` with a Simplified Chinese Windows XP
  server that uses that code page.  This option requires a viewer that reports
  ``clipboard_utf8`` over ``-AgentSocket``.
* ``--vncviewer-bin <path>`` - Path to the built ``vncviewer`` binary
  (default: ``build/vncviewer/vncviewer``).

Use ``desktop`` for general desktop tasks. With ``browser``, the agent enters
URLs through the on-screen address bar and sends Back and Forward keys to the
focused browser. With ``mobile``, the agent uses taps, long presses and drags
for Android input and sends the Back key through VNC. ``scrcpyvncserver`` maps
that key to Android Back. See `Google's supported environments
<https://aistudio.google.com/docs/computer-use#supported-environments>`_.

The agent excludes direct browser navigation (``navigate``) and Android app
lookup and launch (``list_apps`` and ``open_app``) from the relevant profiles.
If the model returns one of these calls anyway, the agent reports that call
as skipped and continues the batch. On Android, it uses the visible launcher
or app drawer to find and open apps.

The desktop agent and Research Assistant share files and persistent notes in
the workspace.  The desktop agent can send a request with ``peer_send_message``
and continue working while the assistant runs.  The assistant uses ``.coord/``
markers to track requests, status, and replies.  It uploads files selected for
Gemini File Search indexing using the configured API key.

The viewer uses UTF-8 when the server supports the extended clipboard protocol.
On the legacy path, ``CLIPBOARD_SET`` returns an error if the text cannot be
represented on the wire.  The agent attaches a screenshot after a non-ASCII
paste.  For exact text checks before saving or submitting, select the text in
the remote application and use ``clipboard_verify_selection`` to compare a
fresh copy against the expected text.

Run ``python3 tools/test_agent_file_io.py`` for offline unit tests of the agent
file I/O tools (or pass ``--live --vnc-host localhost:5901`` for a live VNC
integration test), and ``python3 tools/test_agent_workspace_assistant.py`` for
offline unit tests of the local workspace, persistent memory, remote transfers,
Gemini File Search client, and asynchronous Research Assistant coordination.

System One Visual Tools
~~~~~~~~~~~~~~~~~~~~~~~

The Gemini desktop agent can delegate visual checks and bounded sequences
of GUI actions to the host.  The host sends desktop frames or crops with
visual questions to the TypeSafe System One API or the `Gemini Decisions API
<https://aistudio.google.com/docs/decisions-api>`_.  It evaluates the answers
and runs the configured actions through ``-AgentSocket``.  Gemini receives
a compact result with any circuit breaker reason and up to two images so
it can inspect the current state before continuing.  The local trace keeps
the diagnostic details.

* ``wait_until`` polls for a visual condition such as a progress bar
  completing.  It can require several passing evaluations and capture a
  transient notification.
* ``loop_until`` repeats a bounded action such as scrolling until a target
  appears.  It can try a fallback action if progress stalls.
* ``batch_apply`` evaluates several visible items together, optionally
  applies a reversible action to matching items, and can paginate.  It
  stops applying actions when it detects a change to a pending target.
* ``reconcile_ui_state`` sets and verifies multiple form fields in
  dependency order.  It can locate controls revealed by earlier edits,
  refresh their locations after layout changes, and check validation when a
  field loses focus.  A read-only request checks field values without
  sending desktop input.  Final submissions, payments, and destructive
  controls are blocked.  Local Tesseract is optional for reading text fields.

After a circuit breaker, the agent can inspect the handoff at its baseline
thinking level.  The same breaker on consecutive turns can trigger the
configured recovery thinking level.

With custom tools enabled, the agent enables System One when it finds a
TypeSafe API key (or when ``--system-one-provider gemini`` is selected).  Store
a TypeSafe key in ``typesafe.key`` in the repository root or set
``TYPESAFE_API_KEY``; use ``--typesafe-key-file <path>`` to choose a different
file (checked before the environment variable).  Pass ``--system-one`` to
require a key at startup or ``--no-system-one`` to disable the tools.

Use ``--system-one-provider {auto,typesafe,gemini}`` to select the backend:

* ``typesafe`` (default when ``auto`` sees no Gemini Decision model or URL)
  uses ``jev-latest`` and ``https://api.typesafe.ai/v1/systemone``.
* ``gemini`` uses the Gemini Decisions API (``gemini-decision-2`` by default,
  or ``gemini-decision-1``) at
  ``https://generativelanguage.googleapis.com/v1beta/decisions``, reusing
  ``--api-key-file`` / ``GEMINI_API_KEY`` and ``--rsa2048``.  ``auto`` infers
  ``gemini`` when ``--system-one-model`` starts with ``gemini-decision`` or
  ``--system-one-url`` targets ``generativelanguage.googleapis.com`` or ends
  with ``/decisions``.

``--system-one-model <id>`` and ``--system-one-url <url>`` override the
provider defaults, and ``--system-one-image-resolution
{default,low,medium,high,ultra_high}`` sets the media resolution on Gemini
Decisions image blocks.  The ``system_one`` field in the startup banner shows
the active provider and model.  Pillow, NumPy, and SciPy are optional at
runtime.

Gemini Decisions evaluates ``noul``, ``choice``, and ``score`` questions in a
single pass with zero output tokens (``noul`` covers the full ``[0, 1]`` range
on ``gemini-decision-2``) and does not support ``box`` localization.  As a
result, ``wait_until`` ``locate_box``, ``loop_until`` ``click_target_box``,
``batch_apply`` ``dynamic_box`` / ``click_target_box``, and writable
``reconcile_ui_state`` fields require TypeSafe; with Gemini Decisions, use
caller-supplied ROIs, ``on_match.mode='action'``, ``batch_apply``
``click_relative`` / ``noop_collect``, and ``reconcile_ui_state`` with
``risk_level='read_only'``.

This example uses the Gemini and TypeSafe key files in the repository root.

.. code-block:: sh

  python3 tools/vnc_computer_use_agent.py --vnc-host localhost:5901 --system-one \
      --prompt "Wait for the status panel to show Ready, then report it."

To run System One against Gemini Decisions (``gemini-decision-2``) without a
TypeSafe key:

.. code-block:: sh

  python3 tools/vnc_computer_use_agent.py --vnc-host localhost:5901 \
      --system-one-provider gemini --system-one-model gemini-decision-2 \
      --prompt "Wait for the status panel to show Ready, then report it."

Run ``python3 -m unittest discover -s tools -p 'test_agent_*.py'`` for the
offline agent suite, including the System One and reconciliation tests with
mocked API calls.  The suite requires Pillow.

For live testing, open the `IE6 compatibility exam <tools/system_one_exam_ie6.html>`_
or the `Dispatch Recovery Exam <tools/system_one_recovery_exam_ie6.html>`_
in the VNC desktop's browser.  The recovery exam has two self-scoring
scenarios that exercise dependent dispatch fields, validation on blur,
stale status messages, stalled pagination, and rows that reorder after an
update.  The timer starts at the first exam interaction and freezes when a
passing receipt is issued.  The `recovery exam guide
<tools/system_one_recovery_exam.txt>`_ provides setup, a sample prompt,
and scoring criteria.

For an enabled versus disabled comparison, reset to the same scenario and
use the same model and prompt.  Switch between ``--system-one`` and
``--no-system-one`` and use a separate ``--log-dir`` for each run.
``trace.jsonl`` records per-turn Gemini token usage when returned by the
API, elapsed wall time, and System One outcomes.  The runner prints a
``[TOKENS]`` task summary.  Record the exam time from a passing receipt in
``final.png``.  If a run stops early, record the stop and its elapsed wall
time separately.


HiDPI and Remote Desktop Scaling
--------------------------------

The viewer interface follows the local display scale automatically, including
fractional scaling and macOS Retina displays.  On Linux, the graphical viewer
uses X11 and runs through XWayland in a Wayland session.  It updates the
interface scale when the X11 ``Xft.dpi`` resource changes.

``-ScaleFactor <1..8>`` controls how the remote desktop is drawn.  At the
default of ``1``, each remote framebuffer pixel uses one physical pixel in the
viewer, even when the viewer interface is scaled.  Higher factors enlarge
the desktop using nearest-neighbor pixel duplication.  Pointer input maps
back to remote framebuffer coordinates.

To change the factor in the viewer, open **Options -> Display -> Scaling** and
choose a **Scale factor**.  The setting updates the active session and is
saved in the viewer configuration.

When ``-RemoteResize`` is enabled and supported by the server, the viewer
requests a remote desktop size based on the window's physical client area
divided by ``-ScaleFactor``.  Use ``-DesktopSize WIDTHxHEIGHT`` to request an
explicit initial size in remote framebuffer pixels.

Example::

  vncviewer -ScaleFactor 2 localhost:5900


VNC Notes
---------

In the graphical viewer, press ``Ctrl+Alt+C`` or choose **VNC notes...** from
the viewer menu (``Ctrl+Alt+M``).  Type a note and press **Enter** or click
**Send**.  With ``-ViewOnly``, you can read notes but cannot send them.

VNC notes work without ``-AgentSocket`` or ``-FtpServer``.  If you use the
agent bridge, **Send note to agent...** (``Ctrl+Alt+N``) sends a separate
message to the local AI agent.  All shortcuts shown here use the default
``-ShortcutModifiers``.

UltraVNC TextChat and RealVNC Chat2 display replies in the notes window.
If the window is closed, the viewer shows a notification and marks the menu
item **VNC notes (new)...**.  The viewer keeps a limited history in memory
until you disconnect.

Legacy RealVNC Chat displays replies on the shared desktop, where other
connected users may see them.  For older UltraVNC servers without Unicode
chat support, the viewer sends notes in Latin-1.

Set ``-ChatProtocol`` before connecting to control how the viewer detects
chat support.

* ``Auto`` (default) detects UltraVNC.  For servers advertising RFB 4.1 or
  5.0, the viewer negotiates RFB 4.1 and requests RealVNC Chat and Chat2.
* ``Ultra`` enables TextChat on a known UltraVNC server that does not
  advertise it.
* ``RealVNC`` requests RFB 4.1 even when the server advertises a newer
  version.  The server must enable Chat or Chat2.
* ``Off`` disables VNC notes.


Embedded FTP Server Bridge (RFB File Transfer)
----------------------------------------------

On Unix platforms (Linux and macOS), ``vncviewer`` includes an embedded local
FTP server that bridges standard FTP commands (including ``LIST``/``MLSD``,
``RETR``, ``STOR``/``APPE``, ``REST``, ``SIZE``/``MDTM``, ``MKD``, ``RMD``,
``DELE``, ``RNFR``/``RNTO``, and ``PASV``/``EPSV``/``PORT``/``EPRT``) onto the
remote VNC server's RFB file transfer extension.  It supports TightVNC 2.x
(``Tight2``), TightVNC 1.3.x (``Tight13``), UltraVNC (``Ultra``), and RealVNC
File Transfer and File Manager (``RealVNC``) in both GUI and ``-Headless`` modes.

FTP Bridge Viewer Options
~~~~~~~~~~~~~~~~~~~~~~~~~

* ``-FtpServer`` - Enable the embedded FTP bridge (default: off).  Enable this
  before connecting when the VNC server requires ``Tight`` capability
  negotiation.
* ``-FtpBindAddress <address>`` - Local address to bind to (default:
  ``127.0.0.1``).
* ``-FtpPort <port>`` - Local TCP listen port; ``0`` selects an ephemeral port
  automatically (default: ``2121``).
* ``-FtpUsername <username>`` / ``-FtpPassword <password>`` - Optional login
  credentials required by the local FTP bridge (by default any login is
  accepted).
* ``-FtpProtocol <Auto|Tight2|Tight13|Ultra|RealVNC>`` - Preferred RFB file transfer
  protocol (default: ``Auto``).

TightVNC 4.x authentication
~~~~~~~~~~~~~~~~~~~~~~~~~~~

TightVNC 4.1.0 can advertise the ``Tight2`` file transfer protocol. The
viewer must first negotiate a mutually supported authentication method.
If the server offers only TightVNC primary passwords (``SRP6DUAL``), this
viewer reports the unsupported method and stops before file transfer starts.

RealVNC File Transfer and File Manager
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Enable ``-FtpServer`` before connecting, or use ``--ftp`` with the agent.
With the default ``Auto`` setting, the viewer negotiates RFB 4.1 when the
server advertises RFB 4.1 or 5.0. For newer banners, select
``-FtpProtocol RealVNC`` or ``--ftp-protocol RealVNC`` explicitly.
The server must allow direct connections and enable one of the following
extensions.

* **File Manager (Fops version 3)** supports browsing, downloads, new
  uploads, directory creation, rename and deletion. The bridge checks for
  existing names and rejects duplicate uploads because RealVNC can silently
  create a numbered copy.
* **Legacy File Transfer** lists only individual files offered from the
  server's File Transfer dialog. The FTP root ``/`` stays empty until someone
  offers a file. A successful download consumes the offer. Upload to
  ``/filename`` to send a file to the server's configured destination.
  The server chooses where to save it. Remote directory browsing, folder
  transfers, rename and deletion are unavailable.

Both extensions use temporary files on the viewer computer to determine
upload sizes before transmission. Neither supports resume or append to
existing files.

GUI and CLI Usage
~~~~~~~~~~~~~~~~~

In windowed mode, you can toggle the bridge from the context menu (**FTP
server**), configure persistent defaults under **Options -> Misc -> Enable FTP
server bridge**, and check the active listening URL in **Connection info...**.

Example::

  # Start vncviewer with the embedded FTP bridge on localhost:2121
  vncviewer -FtpServer -FtpPort 2121 localhost:5900

  # Transfer files using any standard FTP client
  curl ftp://127.0.0.1:2121/
  curl -T local.txt ftp://127.0.0.1:2121/remote.txt


Android scrcpy VNC Server (scrcpyvncserver)
-------------------------------------------

On Unix/Linux platforms (excluding macOS), ``scrcpyvncserver`` exposes an
Android device running ``scrcpy-server`` as a VNC server using zero-transcoding
passthrough over RFB Open H.264 encoding (``50``).  Eliminating host-side
decoding, color-space conversion, and re-encoding keeps bridge-induced latency
minimal.

It connects directly over TCP to the local ADB daemon (``127.0.0.1:5037`` by
default) using ``host:transport:<serial>`` and ``localabstract:<socket>`` with
``TCP_NODELAY`` enabled, strips scrcpy's packet header, and uses
scatter-gather ``writev()`` I/O to prepend RFB ``FramebufferUpdate`` and Open
H.264 headers directly onto raw H.264 Annex-B NAL payloads.  The server caches
SPS/PPS parameters, manages decoder reset and recovery flags across new
clients, non-incremental refreshes, encoder reconfigurations, and congestion
or skipped frames, pushes updates with ``ContinuousUpdates`` (``-313``),
forwards rotation or resolution changes via ``ExtendedDesktopSize`` (``-308``)
or ``DesktopSize`` (``-223``), and relays pointer, keyboard, and clipboard
input over the scrcpy control channel.

The bridge also supports TightVNC file transfer over ADB. Use ``Tight2`` for
listing, upload, download, mkdir, rename and delete. ``Tight13`` supports
listing, upload, download and mkdir through the viewer's FTP bridge.
Compatible viewers can negotiate the RFB General Input Interface (GII) for
extended input devices such as styluses and multi-touch pointers.

scrcpyvncserver Options
~~~~~~~~~~~~~~~~~~~~~~~

* ``-Serial <serial>`` - Select the Android device serial (empty auto-selects
  when a single device is connected).
* ``-AdbHost <host>`` / ``-AdbPort <port>`` - ADB daemon address and TCP port
  (default: ``127.0.0.1:5037``).
* ``-ScrcpyServer <path>`` - Path to the ``scrcpy-server`` JAR on the host;
  when omitted, checks ``SCRCPY_SERVER_PATH`` and standard installation paths.
* ``-ScrcpyVersion <version>`` - Override the ``scrcpy-server`` version string
  (auto-detected when launching; in ``-Attach`` mode, specify this for
  versions older than ``3.3.1`` to select the matching control protocol).
* ``-Attach`` - Attach directly to an already-running forward-tunneled H.264
  ``scrcpy-server`` configured with audio disabled and codec/frame metadata
  enabled.  Match ``-Control``, ``-SendDummyByte``, and ``-SendDeviceMeta``,
  and select the socket with ``-ScrcpySocket`` or ``-Scid``.
* ``-MaxSize <px>``, ``-MaxFps <fps>``, ``-BitRate <bps>`` (default:
  ``8000000``), ``-IFrameInterval <sec>`` (default: ``2``), and
  ``-VideoEncoder <name>`` - Configure Android H.264 capture and encoding.
* ``-Control`` / ``-StayAwake`` - Enable the scrcpy input/clipboard control
  channel (default: on) and keep the device awake while connected
  (default: off).
* ``-FileTransfer`` - Enable TightVNC file transfer over ADB (default: on).
  ``-FileTransferRoot <path>`` confines transfers to a directory on the Android
  device. An unset root exposes all paths accessible to ADB.
* ``-GII`` - Enable RFB General Input Interface support (default: on when
  control is enabled). The viewer must also have GII enabled.
* ``-rfbport <port>`` (default: ``5900``), ``-rfbunixpath <path>``,
  ``-localhost``, ``-SecurityTypes <list>`` (default: ``TLSVnc,VncAuth``),
  ``-PasswordFile <path>``, and ``-HostsFile <path>`` - Listener, security, and
  IP access filtering (``-HostsFile`` applies to TCP listeners including
  systemd-activated sockets; connections requiring interactive approval are
  rejected).

Run ``scrcpyvncserver -h`` or see ``scrcpyvncserver(1)`` for the complete
parameter list.

Viewer Requirements and Usage
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Viewers must support RFB Open H.264 encoding (``50``), plus
``ExtendedDesktopSize`` (``-308``) or ``DesktopSize`` (``-223``) for Android
display resizes and ``ContinuousUpdates`` (``-313``) for immediate frame
push delivery.  With an H.264-enabled ``vncviewer``, explicitly set
``-AutoSelect=0 -PreferredEncoding=H.264`` so it stays on Open H.264.

Build the bridge and an H.264-enabled viewer from the repository root.

.. code-block:: sh

  cmake -S . -B build -DENABLE_H264=ON
  cmake --build build --target scrcpyvncserver vncviewer

For an ADB-over-TCP device, replace the example address and use the serial
shown by ``adb devices``. The example uses a loopback listener with VNC
authentication and file transfer disabled.

.. code-block:: sh

  android_serial=192.0.2.10:5555
  adb connect "$android_serial"
  adb devices

  build/unix/scrcpyvncserver/scrcpyvncserver -Serial "$android_serial" \
      -ScrcpyServer /path/to/scrcpy-server -MaxSize 1920 \
      -rfbport 5900 -localhost -SecurityTypes None -FileTransfer=0

Use ``-Attach`` with ``-Serial`` and the matching socket and version options
to reuse an already running forward-tunneled ``scrcpy-server``.

To control Android interactively, run the viewer in another terminal.

.. code-block:: sh

  build/vncviewer/vncviewer -AutoSelect=0 -PreferredEncoding=H.264 \
      -SecurityTypes=None 127.0.0.1::5900

Android Computer Use
~~~~~~~~~~~~~~~~~~~~

For agent control, start a headless viewer with an AgentSocket in one
terminal. Keep it running while the agent is connected.

.. code-block:: sh

  agent_socket_dir=$(mktemp -d)
  printf '%s\n' "$agent_socket_dir/android.sock"
  build/vncviewer/vncviewer -Headless -Shared \
      -AgentSocket "$agent_socket_dir/android.sock" \
      -AutoSelect=0 -PreferredEncoding=H.264 -SecurityTypes=None \
      127.0.0.1::5900

In another terminal, pass the printed socket path and use the Gemini API key
configuration described above.

.. code-block:: sh

  python3 tools/vnc_computer_use_agent.py --environment mobile \
      --socket /path/from/previous/step/android.sock --no-ftp \
      --prompt "Open Calculator from the launcher, enter 37 × 19 + 6, and report the displayed result."

Android input methods can compose or change characters sent as keystrokes.
For exact text, use ``paste_text_at`` with clipboard synchronization enabled
and verify the resulting field before submitting.

To enable agent file tools, start the bridge with ``-FileTransfer=1`` and set
``-FileTransferRoot`` to a directory under your control on Android. Start the
viewer with ``-FtpServer -FtpProtocol Tight2`` and omit its explicit
``-SecurityTypes=None`` so it can negotiate Tight. Run the agent with ``--ftp``
in place of ``--no-ftp``. The file tools map ``/`` to the configured root on
Android, so ``/notes.txt`` refers to a file inside that directory.


RDP-to-VNC Bridge (rdpvncserver)
--------------------------------

On Linux, ``rdpvncserver`` uses FreeRDP to expose a Windows or other RDP
desktop to VNC viewers.  The first authenticated VNC client starts the RDP
session, which viewers can share.  The bridge relays keyboard and pointer
input and cursor updates.  It synchronizes clipboard text in both directions
when the RDP server provides the clipboard channel.

Standard VNC viewers receive decoded framebuffer updates.  The bridge can
also forward compatible full-frame AVC420 streams directly to viewers that
negotiate RFB Open H.264.  Dynamic resizing requires
``ExtendedDesktopSize`` on the VNC side and the MS-RDPEDISP display-control
channel on the RDP side.

Build and Connect
~~~~~~~~~~~~~~~~~

The bridge is optional and requires FreeRDP 3.2 or later in the 3.x series
and the ``freerdp3``, ``freerdp-client3``, and ``winpr3`` pkg-config modules.
Build it from the repository root.

.. code-block:: sh

  cmake -S . -B build -DBUILD_RDPVNCSERVER=ON
  cmake --build build --target rdpvncserver vncpasswd

For a local VNC listener, create a VNC password file with ``vncpasswd``.
Store the upstream RDP password on the first line of a separate file readable
only by your account.  Replace the RDP hostname and username in the example.

.. code-block:: sh

  mkdir -p "$HOME/.config/tigervnc"
  build/unix/vncpasswd/vncpasswd "$HOME/.config/tigervnc/rdp-bridge.passwd"

  build/unix/rdpvncserver/rdpvncserver \
      -RdpHost windows.example.com -RdpUser your-user \
      -RdpPasswordFile "$HOME/.config/tigervnc/rdp-password" \
      -localhost -rfbport 5901 -SecurityTypes TLSVnc \
      -PasswordFile "$HOME/.config/tigervnc/rdp-bridge.passwd"

In another terminal, connect with ``vncviewer 127.0.0.1::5901`` and enter the
VNC password.

Passwordless VNC on Loopback
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

For local testing, ``-SecurityTypes None`` disables VNC authentication and
encryption, and ``-localhost`` limits the VNC listener to loopback.  The bridge
still uses the upstream RDP credentials.  This example assumes a test RDP
service on ``localhost:3390`` and uses ``-RdpIgnoreCert`` to accept its test
certificate.

.. code-block:: sh

  build/unix/rdpvncserver/rdpvncserver \
      -RdpHost localhost -RdpPort 3390 -RdpUser your-user \
      -RdpPasswordFile "$HOME/.config/tigervnc/rdp-password" \
      -RdpIgnoreCert -localhost -rfbport 5901 -SecurityTypes None

In another terminal, open the windowed viewer.

.. code-block:: sh

  vncviewer -SecurityTypes=None localhost:1

The viewer address ``localhost:1`` selects VNC port ``5901``.  The bridge
selects the upstream port separately with ``-RdpPort``, which defaults to
``3389``.  If the viewer reports ``End of stream`` after choosing security
type ``None``, check the bridge's ``RdpSession`` log for an upstream
connection, certificate, or authentication error.

rdpvncserver Options
~~~~~~~~~~~~~~~~~~~~

* ``-RdpHost <host>`` and ``-RdpPort <port>`` select the upstream RDP server
  (defaults to ``127.0.0.1:3389``).  Use ``-RdpDomain <domain>`` when the
  RDP account requires a Windows domain.
* Supply the upstream password with ``-RdpPasswordFile <path>`` or the
  ``RDPVNCSERVER_PASSWORD`` environment variable.  ``-PasswordFile`` controls
  VNC authentication.
* ``-RdpIgnoreCert`` accepts untrusted or changed upstream TLS certificates.
  Certificate verification is enabled by default.
* ``-RdpClipboard=0``, ``-RdpDynamicResize=0``, and
  ``-RdpH264Passthrough=0`` disable their respective features.
* ``-RdpIdleDisconnectSec <sec>`` keeps the upstream session alive for a
  grace period after the last viewer leaves (default ``0``).
  ``-RdpReconnectAttempts <count>`` sets the number of retries after an
  unexpected RDP disconnect (default ``0``).

Run ``rdpvncserver --help`` or see ``rdpvncserver(1)`` for the complete
parameter list.


Legal
=====

Incomplete and generally out of date copyright list::

        Copyright (C) 1999 AT&T Laboratories Cambridge
        Copyright (C) 2002-2005 RealVNC Ltd.
        Copyright (C) 2000-2006 TightVNC Group
        Copyright (C) 2005-2006 Martin Koegler
        Copyright (C) 2005-2006 Sun Microsystems, Inc.
        Copyright (C) 2006 OCCAM Financial Technology
        Copyright (C) 2000-2008 Constantin Kaplinsky
        Copyright (C) 2004-2017 Peter Astrand for Cendio AB
        Copyright (C) 2010 Antoine Martin
        Copyright (C) 2010 m-privacy GmbH
        Copyright (C) 2009-2011 D. R. Commander
        Copyright (C) 2009-2011 Pierre Ossman for Cendio AB
        Copyright (C) 2004, 2009-2011 Red Hat, Inc.
        Copyright (C) 2009-2026 TigerVNC team
        All Rights Reserved.

This software is distributed under the GNU General Public Licence as published
by the Free Software Foundation.  See the file LICENCE.TXT for the conditions
under which this software is made available.  AgentVNC is derived from TigerVNC
and also contains code from other sources.  See the Acknowledgements section
below, and the individual source files, for details of the conditions under
which they are made available.


All Platforms
=============

All versions of AgentVNC contain the following programs:

* vncviewer - the cross-platform VNC viewer (derived from TigerVNC Viewer),
              written using FLTK.  vncviewer connects to a VNC server and
              allows you to interact with the remote desktop being displayed by
              the VNC server.  The VNC server can be running on a Windows or a
              Unix/Linux machine.

Building ``vncviewer`` requires FLTK 1.4 or a newer 1.x release.  On Unix
platforms other than macOS, FLTK must include X11 support.  See
`BUILDING.txt <BUILDING.txt>`_ for build instructions.


Windows-specific
================

The Windows version of AgentVNC contains the following programs:

* winvnc - the VNC server for Windows.  winvnc allows a Windows desktop to be
           accessed remotely using a VNC viewer.

WARNING: winvnc is currently unmaintained and may not function correctly.

winvnc may not work if the Fast user switching or Remote desktop features are
in use.


Unix/Linux-specific (not Mac)
=============================

The Unix/Linux version of AgentVNC contains the following programs:

* Xvnc - the VNC server for Unix.  Xvnc is both a VNC server and an X server
         with a "virtual" framebuffer.  You should normally use the vncserver
         service to start Xvnc.

* vncpasswd - a program which allows you to change the VNC password used to
              access your VNC server sessions (assuming that VNC authentication
              is being used.) This command must be run to set a password before
              using VNC authentication with any of the servers or services.

* vncconfig - a program which is used to configure and control a running
              instance of Xvnc.

* x0vncserver - an inefficient VNC server which continuously polls any X
                display, allowing it to be controlled via VNC.  It is intended
                mainly as a demonstration of a simple VNC server.

* w0vncserver - a VNC server for Wayland compositors which gives control
                over your local Wayland session.

* scrcpyvncserver - a zero-transcoding VNC server that bridges Android
                    ``scrcpy-server`` H.264 streams over ADB to RFB Open H.264
                    viewers.

* rdpvncserver - an optional RDP-to-VNC bridge server for Linux that connects
                 to an upstream RDP desktop using FreeRDP.

It also contains the following systemd service:

* vncserver@.service - a service to start a user session with Xvnc and one of
                       the desktop environments available on the system.

ACKNOWLEDGEMENTS
================

This distribution contains public domain DES software by Richard Outerbridge.
This is:

    Copyright (c) 1988,1989,1990,1991,1992 by Richard Outerbridge.
    (GEnie : OUTER; CIS : [71755,204]) Graven Imagery, 1992.


This distribution contains software from the X Window System.  This is:

 Copyright 1987, 1988, 1998  The Open Group
 
 Permission to use, copy, modify, distribute, and sell this software and its
 documentation for any purpose is hereby granted without fee, provided that
 the above copyright notice appear in all copies and that both that
 copyright notice and this permission notice appear in supporting
 documentation.
 
 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.
 
 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
 OPEN GROUP BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
 AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 
 Except as contained in this notice, the name of The Open Group shall not be
 used in advertising or otherwise to promote the sale, use or other dealings
 in this Software without prior written authorization from The Open Group.
 
 
 Copyright 1987, 1988 by Digital Equipment Corporation, Maynard, Massachusetts.
 
                         All Rights Reserved
 
 Permission to use, copy, modify, and distribute this software and its 
 documentation for any purpose and without fee is hereby granted, 
 provided that the above copyright notice appear in all copies and that
 both that copyright notice and this permission notice appear in 
 supporting documentation, and that the name of Digital not be
 used in advertising or publicity pertaining to distribution of the
 software without specific, written prior permission.  
 
 DIGITAL DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE, INCLUDING
 ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO EVENT SHALL
 DIGITAL BE LIABLE FOR ANY SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR
 ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION,
 ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS
 SOFTWARE.
