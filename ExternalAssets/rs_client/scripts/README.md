# rs_client/scripts — the headless runner, and in-editor tools

Each file's docstring is its documentation; this page only says what it is.

The stage harness and everything that only exists for the stages — the stage folders, `StageRunner`,
the staircase and sweep drivers, the goldens and the in-UE verifies — live in the testbed
(`RealisticSensorsTestbed`, its `stages/` folder and `stages/README.md`; testbed plan 2.2a). They run
through the runner below, which stays here because it is the general headless-launch tool every
consumer uses.

| file | what it is |
|---|---|
| `run_stage_headless.sh` | the headless runner: refuse beside a running engine or a held lock → launch the engine on `BOOT_MAP` (required; there is no default) → poll the RPC port → run a stage's `test.py` (`$RS_STAGES_DIR/<stage>/test.py`) or any `--verify <script>` (no stage needed; a name after the script only names the log) → kill only the engine it launched. All paths derive from the script's own location (plugin → parent project); it mints a per-run `ApiToken` through a command-line `-ini` override (the project ini is never edited), and keeps this checkout's rs_client first on `PYTHONPATH`, the caller's after it |
| `ue_engine_pin.sh` | the engine checks the runner sources: the 5.8 version pin, BuildId against the project's and plugins' binaries, the packaged-build checks |
| `enable_wsl_rpc.ps1` | (the network path only, `RS_RPC_TRANSPORT=tcp`; the runner's default relay needs no rule) one-time elevated-PowerShell firewall rule: WSL vNIC subnet → Windows :8991 only. On a machine whose group policy ignores local rules on the Public profile it adds nothing, prints the program rule that works there, and exits 2 |
| `edit_thermal_library.py` | in-editor edit of a material thermal library asset or a semantic palette's thermal values |
| `edit_climate_profile.py` | in-editor edit of a climate profile preset |
