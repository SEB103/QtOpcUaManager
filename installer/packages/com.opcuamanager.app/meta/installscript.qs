/*
    Component install script.

    Creates Start Menu shortcuts for the application and the Maintenance Tool,
    and an optional desktop shortcut controlled by a checkbox added to the
    Start Menu selection page. @ProductName@, @ExeName@ and @MaintenanceToolName@
    are substituted at package time; @TargetDir@, @StartMenuDir@ and @DesktopDir@
    are Qt IFW runtime variables resolved during installation.

    It also stops the server host and runtime before an update or uninstall
    replaces their files, removes the host autostart entry on uninstall, and
    optionally adds an inbound Windows Firewall rule for the server runtime
    (offered during installation; adding the rule asks for administrator rights).
*/

var AutostartValueName = "OpcUaManagerServerHost";
var FirewallRuleName = "OpcUaManager OPC UA Server";

// Native path with doubled single quotes, for use inside a PowerShell '...' literal.
function psPath(path)
{
    return path.replace(/\//g, "\\").replace(/'/g, "''");
}

// Removes the host autostart value, but only when it points into this install.
function removeAutostartEntry()
{
    var target = psPath(installer.value("TargetDir"));
    var script = "try { $k = 'HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\Run'; " +
        "$v = (Get-ItemProperty -Path $k -Name '" + AutostartValueName + "' -ErrorAction Stop)." +
        AutostartValueName + "; " +
        "if ($v.ToLower().Contains(('" + target + "\\').ToLower())) { " +
        "Remove-ItemProperty -Path $k -Name '" + AutostartValueName + "' } } catch { }; exit 0";
    installer.execute("powershell", ["-NoProfile", "-NonInteractive",
                                     "-ExecutionPolicy", "Bypass", "-Command", script]);
}

function Component()
{
    // Add the "create desktop shortcut" checkbox to the Start Menu page.
    if (systemInfo.productType === "windows") {
        try {
            installer.addWizardPageItem(component, "DesktopShortcutForm",
                                        QInstaller.StartMenuSelection);
        } catch (e) {
            // The checkbox is optional; ignore if the page item cannot be added.
        }

        // Offered on every fresh install. The installer normally runs as invoker and is not
        // elevated yet when components are loaded, so hasAdminRights() would hide the option;
        // the netsh call is an elevated operation and asks for administrator rights itself.
        if (installer.isInstaller()) {
            try {
                installer.addWizardPageItem(component, "FirewallForm",
                                            QInstaller.StartMenuSelection);
            } catch (e) {
                // Optional page item; the rule is then simply not offered.
            }
        }

        // Autostart cleanup on uninstall only: the stop operation below also
        // runs during an update, which must keep the user's autostart choice.
        if (installer.isUninstaller()) {
            try {
                installer.uninstallationStarted.connect(removeAutostartEntry);
            } catch (e) {
                // Best effort: a stale Run value only fails silently at logon.
            }
        }
    }
}

Component.prototype.createOperations = function()
{
    // Extract the component payload into the target directory.
    component.createOperations();

    if (systemInfo.productType !== "windows")
        return;

    var target = installer.value("TargetDir");
    var exe = target + "/@ExeName@.exe";
    var maintenanceTool = target + "/@MaintenanceToolName@.exe";
    var nativeTarget = psPath(target);

    // Stop the server host and runtime before their files are replaced or
    // removed. IFW undoes operations in reverse registration order, so this
    // operation is registered right after the payload extraction: its undo
    // (the stop) then runs first on update and uninstall, before the extracted
    // files are deleted. The forward command is a no-op. Everything is
    // best effort (exit code is always 0) and only touches processes whose
    // image lives in the install directory; the Maintenance Tool is never
    // matched because only the two server executables are selected by name.
    var stopScript = "$t = '" + nativeTarget + "'; " +
        "try { & ($t + '\\opcuamanager-cli.exe') host stop *> $null } catch { }; " +
        "Get-Process -Name OpcUaServerHost, OpcUaServerRuntime -ErrorAction SilentlyContinue | " +
        "Where-Object { $_.Path -like ($t + '\\*') } | Stop-Process -Force -ErrorAction SilentlyContinue; " +
        "exit 0";
    component.addOperation("Execute", "cmd", "/c", "exit 0",
        "UNDOEXECUTE", "powershell", "-NoProfile", "-NonInteractive",
        "-ExecutionPolicy", "Bypass", "-Command", stopScript);

    // Start Menu: application launcher.
    component.addOperation("CreateShortcut", exe,
        "@StartMenuDir@/@ProductName@.lnk",
        "workingDirectory=" + target,
        "iconPath=" + exe, "iconId=0",
        "description=Launch @ProductName@");

    // Start Menu: Maintenance Tool (update / modify / uninstall).
    component.addOperation("CreateShortcut", maintenanceTool,
        "@StartMenuDir@/@ProductName@ Maintenance Tool.lnk",
        "workingDirectory=" + target,
        "iconPath=" + maintenanceTool, "iconId=0",
        "description=Modify, update or uninstall @ProductName@");

    // Optional desktop shortcut (default on).
    var wantDesktop = false;
    try {
        var page = component.userInterface("DesktopShortcutForm");
        if (page && page.desktopCheckBox)
            wantDesktop = page.desktopCheckBox.checked;
    } catch (e) {
        wantDesktop = false;
    }
    if (wantDesktop) {
        component.addOperation("CreateShortcut", exe,
            "@DesktopDir@/@ProductName@.lnk",
            "workingDirectory=" + target,
            "iconPath=" + exe, "iconId=0",
            "description=Launch @ProductName@");
    }

    // Optional inbound firewall rule for the server runtime (default off).
    // On an update the page is not shown, so reuse the stored choice.
    var wantFirewall = (installer.value("FirewallRule") === "true");
    try {
        var fwPage = component.userInterface("FirewallForm");
        if (fwPage && fwPage.firewallCheckBox)
            wantFirewall = fwPage.firewallCheckBox.checked;
    } catch (e) {
        // Page not present (updater or uninstaller): keep the stored value.
    }
    installer.setValue("FirewallRule", wantFirewall ? "true" : "false");
    if (wantFirewall) {
        component.addElevatedOperation("Execute", "netsh", "advfirewall", "firewall",
            "add", "rule", "name=" + FirewallRuleName, "dir=in", "action=allow",
            "program=" + target.replace(/\//g, "\\") + "\\OpcUaServerRuntime.exe",
            "enable=yes", "profile=domain,private",
            "UNDOEXECUTE", "netsh", "advfirewall", "firewall", "delete", "rule",
            "name=" + FirewallRuleName);
    }
};
