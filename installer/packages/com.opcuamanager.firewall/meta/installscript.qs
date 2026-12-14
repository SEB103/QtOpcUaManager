/*
    Firewall component install script.

    Adds the inbound Windows Firewall rule "OpcUaManager OPC UA Server" for
    OpcUaServerRuntime.exe in the installation directory (profiles Domain and
    Private) and removes it when the component is deselected in the Maintenance
    Tool or the product is uninstalled. The rule is the one the application
    suggests in its autostart-server dialog. Both steps run elevated and ask for
    administrator rights.
*/

var FirewallRuleName = "OpcUaManager OPC UA Server";

// Text with doubled single quotes, for use inside a PowerShell '...' literal.
function psQuote(text)
{
    return "'" + text.replace(/'/g, "''") + "'";
}

// Runs a PowerShell command without profile or prompts.
function powershell(command)
{
    return ["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
            "-Command", command];
}

function Component()
{
}

Component.prototype.createOperations = function()
{
    component.createOperations();

    if (systemInfo.productType !== "windows")
        return;

    var runtime = installer.value("TargetDir").replace(/\//g, "\\") + "\\OpcUaServerRuntime.exe";
    var name = psQuote(FirewallRuleName);

    // Remove a rule of the same name first, so repeating the step never leaves
    // two rules; a failure to create the rule fails the operation.
    var addRule = "try { " +
        "Remove-NetFirewallRule -DisplayName " + name + " -ErrorAction SilentlyContinue; " +
        "New-NetFirewallRule -DisplayName " + name + " -Direction Inbound -Action Allow " +
        "-Program " + psQuote(runtime) + " -Profile Domain,Private -ErrorAction Stop | Out-Null; " +
        "exit 0 } catch { Write-Error $_; exit 1 }";
    // Removing never fails: a rule deleted by hand is not an error.
    var removeRule = "Remove-NetFirewallRule -DisplayName " + name +
        " -ErrorAction SilentlyContinue; exit 0";

    // More than ten parameters: the string-list form of addElevatedOperation.
    component.addElevatedOperation("Execute",
        powershell(addRule).concat(["UNDOEXECUTE"], powershell(removeRule)));
};
