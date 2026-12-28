# Allow WSL -> Windows on RS's HTTP RPC port (8991) only.
# Scoped to 172.16.0.0/12, which covers all the IPs Hyper-V hands out to WSL.
# NOTE: that range is WIDER than WSL (testbed 2.3; 1.5 review F10): it is every
# 172.16-31 private network, so on a site LAN or VPN that uses 172.16/12 this
# rule admits those machines to 8991 too (UE binds 0.0.0.0:8991, profile Any).
# RS refuses to listen on such a bind without an ApiToken, which is what keeps
# them out; narrow RemoteAddress to your vEthernet (WSL) prefix to keep the
# rule to WSL.
#
# Run once, from an elevated PowerShell:
#   powershell -ExecutionPolicy Bypass -File enable_wsl_rpc.ps1
#
# To remove later:
#   Remove-NetFirewallRule -DisplayName "RealisticSensors RPC (WSL)"
#
# NOTE: on a machine whose group policy sets AllowLocalFirewallRules=False on the
# Public profile (seen on a corporate-managed machine, 2026-11-05), Windows ignores
# every locally added rule there, and the WSL adapter has no network profile of its
# own, so it falls under Public (inferred: it is absent from Get-NetConnectionProfile).
# The rule below then shows Enabled and passes nothing. The script checks that first
# (no elevation needed), adds nothing, prints the rule that did work on such a
# machine (a program rule on the Domain profile, reached over the VPN IP), and exits 2.
# The other way round, with no admin step at all: a Windows-side relay, or WSL's
# mirrored networking.

param(
    # The engine the program rule names, on a policy-managed machine.
    [string]$EditorExe = "<engine folder>\Engine\Binaries\Win64\UnrealEditor.exe",
    # RS's RPC port (the project's HttpPort).
    [int]$Port = 8991
)

$RuleName = "RealisticSensors RPC (WSL)"

$Public = Get-NetFirewallProfile -PolicyStore ActiveStore -Name Public
if ("$($Public.AllowLocalFirewallRules)" -eq "False") {
    Write-Host "Group policy ignores locally added firewall rules on the Public profile here"
    Write-Host "(AllowLocalFirewallRules = False). WSL's adapter falls under Public, so the rule this"
    Write-Host "script adds would show Enabled and pass nothing. Nothing was changed."
    Write-Host ""
    Write-Host "What worked on such a machine: a program rule on the Domain profile, which WSL reaches"
    Write-Host "over the VPN tunnel's IP (the VPN must be connected during runs). From an elevated PowerShell:"
    Write-Host "  New-NetFirewallRule -DisplayName 'UnrealEditor (RS RPC)' -Direction Inbound -Program '$EditorExe' -Protocol TCP -LocalPort $Port -Action Allow -Profile Domain"
    Write-Host "Other machines on the Domain network then reach port $Port too; RS listens there only with an ApiToken."
    Write-Host "Pass -EditorExe with your engine's UnrealEditor.exe to print the exact rule; each exe path needs its own rule."
    exit 2
}

$Existing = Get-NetFirewallRule -DisplayName $RuleName -ErrorAction SilentlyContinue
if ($Existing) {
    Write-Host "Rule already exists - removing and re-creating to ensure scope is current."
    Remove-NetFirewallRule -DisplayName $RuleName
}

$Params = @{
    DisplayName   = $RuleName
    Direction     = "Inbound"
    Action        = "Allow"
    Protocol      = "TCP"
    LocalPort     = $Port
    # Wider than WSL: every 172.16-31 network (the header's NOTE).
    RemoteAddress = "172.16.0.0/12"
    Profile       = "Any"
    Description   = "Allow WSL clients to reach RealisticSensors /rpc on UE. Created by rs_client/scripts/enable_wsl_rpc.ps1."
}
New-NetFirewallRule @Params

Write-Host ""
Write-Host "NOTE: the rule admits 172.16.0.0/12, every 172.16-31 network, not only WSL's:"
Write-Host "  on a LAN or VPN in that range, those machines reach $Port too. RS listens there only with an ApiToken."
Write-Host "Rule added. Verify with:"
Write-Host "  Get-NetFirewallRule -DisplayName 'RealisticSensors RPC (WSL)' | Format-List Direction,Action,Enabled,Profile"
