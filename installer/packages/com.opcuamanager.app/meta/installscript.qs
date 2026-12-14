/*
    Component install script.

    Creates Start Menu shortcuts for the application and the Maintenance Tool,
    and an optional desktop shortcut controlled by a checkbox added to the
    Start Menu selection page. @ProductName@, @ExeName@ and @MaintenanceToolName@
    are substituted at package time; @TargetDir@, @StartMenuDir@ and @DesktopDir@
    are Qt IFW runtime variables resolved during installation.

    It also stops the server host and runtime before an update or uninstall
    replaces their files and removes the host autostart entry on uninstall,
    and refreshes the Maintenance Tool's wizard configuration (update.rcc).
    The Windows Firewall rule is the separate component com.opcuamanager.firewall;
    this script only keeps the rule of installations that chose it in 1.7.0.

    In the Maintenance Tool's "Add or remove components" mode this component can
    be cleared: the tool then asks whether to remove the program and, when the
    user agrees, removes it completely, like "Remove all components".
*/

var AutostartValueName = "OpcUaManagerServerHost";
var FirewallRuleName = "OpcUaManager OPC UA Server";

// Texts of the Maintenance Tool's "Add or remove components" mode, by installer
// language (ASCII escapes keep the file independent of the script encoding).
var Texts = {
    en: { description: "The @ProductName@ application. Clearing it removes the program completely, together with all its components and the Maintenance Tool.",
          removeTitle: "Remove @ProductName@",
          removeQuestion: "You cleared @ProductName@. The program is removed completely, together with all its components and the Maintenance Tool.\n\nDo you want to remove @ProductName@?",
          removeButton: "Uninstall" },
    de: { description: "Die Anwendung @ProductName@. Wenn Sie sie abw\u00e4hlen, wird das Programm vollst\u00e4ndig entfernt, mit allen Komponenten und dem Maintenance Tool.",
          removeTitle: "@ProductName@ entfernen",
          removeQuestion: "Sie haben @ProductName@ abgew\u00e4hlt. Das Programm wird vollst\u00e4ndig entfernt, mit allen Komponenten und dem Maintenance Tool.\n\nM\u00f6chten Sie @ProductName@ entfernen?",
          removeButton: "Deinstallieren" },
    fr: { description: "L'application @ProductName@. Si vous la d\u00e9cochez, le programme est enti\u00e8rement supprim\u00e9, avec tous ses composants et le Maintenance Tool.",
          removeTitle: "Supprimer @ProductName@",
          removeQuestion: "Vous avez d\u00e9coch\u00e9 @ProductName@. Le programme est enti\u00e8rement supprim\u00e9, avec tous ses composants et le Maintenance Tool.\n\nVoulez-vous supprimer @ProductName@ ?",
          removeButton: "D\u00e9sinstaller" },
    it: { description: "L'applicazione @ProductName@. Deselezionandola, il programma viene rimosso completamente, con tutti i componenti e il Maintenance Tool.",
          removeTitle: "Rimuovi @ProductName@",
          removeQuestion: "\u00c8 stato deselezionato @ProductName@. Il programma viene rimosso completamente, con tutti i componenti e il Maintenance Tool.\n\nRimuovere @ProductName@?",
          removeButton: "Disinstalla" },
    ru: { description: "\u041f\u0440\u0438\u043b\u043e\u0436\u0435\u043d\u0438\u0435 @ProductName@. \u0415\u0441\u043b\u0438 \u0441\u043d\u044f\u0442\u044c \u043e\u0442\u043c\u0435\u0442\u043a\u0443, \u043f\u0440\u043e\u0433\u0440\u0430\u043c\u043c\u0430 \u0431\u0443\u0434\u0435\u0442 \u0443\u0434\u0430\u043b\u0435\u043d\u0430 \u043f\u043e\u043b\u043d\u043e\u0441\u0442\u044c\u044e, \u0432\u043c\u0435\u0441\u0442\u0435 \u0441\u043e \u0432\u0441\u0435\u043c\u0438 \u043a\u043e\u043c\u043f\u043e\u043d\u0435\u043d\u0442\u0430\u043c\u0438 \u0438 Maintenance Tool.",
          removeTitle: "\u0423\u0434\u0430\u043b\u0435\u043d\u0438\u0435 @ProductName@",
          removeQuestion: "\u0412\u044b \u0441\u043d\u044f\u043b\u0438 \u043e\u0442\u043c\u0435\u0442\u043a\u0443 \u0441 @ProductName@. \u041f\u0440\u043e\u0433\u0440\u0430\u043c\u043c\u0430 \u0431\u0443\u0434\u0435\u0442 \u0443\u0434\u0430\u043b\u0435\u043d\u0430 \u043f\u043e\u043b\u043d\u043e\u0441\u0442\u044c\u044e, \u0432\u043c\u0435\u0441\u0442\u0435 \u0441\u043e \u0432\u0441\u0435\u043c\u0438 \u043a\u043e\u043c\u043f\u043e\u043d\u0435\u043d\u0442\u0430\u043c\u0438 \u0438 Maintenance Tool.\n\n\u0423\u0434\u0430\u043b\u0438\u0442\u044c @ProductName@?",
          removeButton: "\u0423\u0434\u0430\u043b\u0438\u0442\u044c" },
    uk: { description: "\u0417\u0430\u0441\u0442\u043e\u0441\u0443\u043d\u043e\u043a @ProductName@. \u042f\u043a\u0449\u043e \u0437\u043d\u044f\u0442\u0438 \u043f\u043e\u0437\u043d\u0430\u0447\u043a\u0443, \u043f\u0440\u043e\u0433\u0440\u0430\u043c\u0443 \u0431\u0443\u0434\u0435 \u0432\u0438\u0434\u0430\u043b\u0435\u043d\u043e \u043f\u043e\u0432\u043d\u0456\u0441\u0442\u044e, \u0440\u0430\u0437\u043e\u043c \u0437 \u0443\u0441\u0456\u043c\u0430 \u043a\u043e\u043c\u043f\u043e\u043d\u0435\u043d\u0442\u0430\u043c\u0438 \u0442\u0430 Maintenance Tool.",
          removeTitle: "\u0412\u0438\u0434\u0430\u043b\u0435\u043d\u043d\u044f @ProductName@",
          removeQuestion: "\u0412\u0438 \u0437\u043d\u044f\u043b\u0438 \u043f\u043e\u0437\u043d\u0430\u0447\u043a\u0443 \u0437 @ProductName@. \u041f\u0440\u043e\u0433\u0440\u0430\u043c\u0443 \u0431\u0443\u0434\u0435 \u0432\u0438\u0434\u0430\u043b\u0435\u043d\u043e \u043f\u043e\u0432\u043d\u0456\u0441\u0442\u044e, \u0440\u0430\u0437\u043e\u043c \u0437 \u0443\u0441\u0456\u043c\u0430 \u043a\u043e\u043c\u043f\u043e\u043d\u0435\u043d\u0442\u0430\u043c\u0438 \u0442\u0430 Maintenance Tool.\n\n\u0412\u0438\u0434\u0430\u043b\u0438\u0442\u0438 @ProductName@?",
          removeButton: "\u0412\u0438\u0434\u0430\u043b\u0438\u0442\u0438" }
};

// Returns the text for key in the installer's language, English otherwise.
function text(key)
{
    var language = String(installer.value("UILanguage", "en")).substring(0, 2).toLowerCase();
    var table = Texts[language] || Texts.en;
    return table[key];
}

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
    // "Add or remove components": describe what clearing this component does and
    // ask before removing the program.
    if (installer.isPackageManager()) {
        component.setValue("Description", text("description"));
        installer.currentPageChanged.connect(this, Component.prototype.onCurrentPageChanged);
    }

    // Add the "create desktop shortcut" checkbox to the Start Menu page.
    if (systemInfo.productType === "windows") {
        try {
            installer.addWizardPageItem(component, "DesktopShortcutForm",
                                        QInstaller.StartMenuSelection);
        } catch (e) {
            // The checkbox is optional; ignore if the page item cannot be added.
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

Component.prototype.onCurrentPageChanged = function(page)
{
    if (!installer.isPackageManager())
        return;

    // The page's default subtitle runs over two lines and under the product name
    // of the header banner; the component description says the same.
    if (page === QInstaller.ComponentSelection) {
        gui.pageById(QInstaller.ComponentSelection).subTitle = " ";
        return;
    }

    // Removing only this component would leave the Maintenance Tool, the install
    // folder and the Windows uninstall entry behind. After a confirmation the
    // run becomes a complete uninstallation instead; otherwise the user returns
    // to the component selection.
    if (page !== QInstaller.ReadyForInstallation || !component.uninstallationRequested())
        return;
    var answer = QMessageBox.question("removeApplication", text("removeTitle"),
                                      text("removeQuestion"), QMessageBox.Yes | QMessageBox.No);
    if (answer === QMessageBox.Yes) {
        installer.setUninstaller();
        // The page set its button text for an update when it was entered; the
        // action button is IFW's commit or next button.
        gui.setWizardPageButtonText(QInstaller.ReadyForInstallation, buttons.CommitButton,
                                    text("removeButton"));
        gui.setWizardPageButtonText(QInstaller.ReadyForInstallation, buttons.NextButton,
                                    text("removeButton"));
    } else {
        gui.clickButton(buttons.BackButton);
    }
};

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

    // IFW writes the Maintenance Tool's wizard configuration (config.xml, style
    // sheet, images) only on the first installation and keeps the variables of
    // that installation, so an updated tool still showed the first version's
    // title and style. The payload carries the current configuration as
    // update.rcc; IFW uses DefaultResourceReplacement when it writes the tool at
    // the end of this run. The variables are stored in the tool's .ini file.
    installer.setValue("DefaultResourceReplacement", target + "/update.rcc");
    installer.setValue("Title", "@ProductName@ @Version@ Setup");
    installer.setValue("ProductVersion", "@Version@");

    // Version 1.7.0 offered the firewall rule as a checkbox of this component and
    // stored the choice in FirewallRule. An update replaces this component's
    // operations, which would remove that rule, so it is added again here for
    // those installations only. New installations use com.opcuamanager.firewall.
    if (installer.value("FirewallRule") === "true") {
        component.addElevatedOperation("Execute", "netsh", "advfirewall", "firewall",
            "add", "rule", "name=" + FirewallRuleName, "dir=in", "action=allow",
            "program=" + target.replace(/\//g, "\\") + "\\OpcUaServerRuntime.exe",
            "enable=yes", "profile=domain,private",
            "UNDOEXECUTE", "netsh", "advfirewall", "firewall", "delete", "rule",
            "name=" + FirewallRuleName);
    }
};
