'use strict';

const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');
const vscode = require('vscode');
const { LanguageClient } = require('vscode-languageclient/node');

let client = null;
let settingPathFromButton = false; // set while the extension itself updates say.lsp.path

/**
 * Check whether the configured say-lsp executable exists or is on PATH.
 */
function findLspBinary(configuredPath) {
  if (!configuredPath || !configuredPath.trim()) {
    return null;
  }
  const cmd = configuredPath.trim();

  // Explicit path (absolute or containing path separator)
  if (path.isAbsolute(cmd) || cmd.includes('/') || cmd.includes('\\')) {
    return fs.existsSync(cmd) ? cmd : null;
  }

  // Search PATH
  const locator = process.platform === 'win32' ? 'where' : 'which';
  try {
    const out = execFileSync(locator, [cmd], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'ignore'],
      timeout: 3000
    });
    const first = out.split(/\r?\n/).map(s => s.trim()).find(Boolean);
    return first || null;
  } catch {
    return null;
  }
}

/**
 * Look for a built say-lsp inside the open workspace folders (e.g. engine/say-lsp.exe after build.bat).
 * It is only ever OFFERED to the user; it is used only after they click the button.
 */
function findWorkspaceLsp() {
  const exe = process.platform === 'win32' ? 'say-lsp.exe' : 'say-lsp';
  for (const folder of vscode.workspace.workspaceFolders || []) {
    for (const rel of [path.join('engine', exe), exe]) {
      const candidate = path.join(folder.uri.fsPath, rel);
      if (fs.existsSync(candidate)) {
        return candidate;
      }
    }
  }
  return null;
}

function showMissingLspError(configuredPath, context) {
  const msg = `Say language server ("${configuredPath}") was not found. Build say-lsp or set "say.lsp.path" in Settings.`;
  const local = findWorkspaceLsp();
  const useLocal = local ? `Use ${path.basename(path.dirname(local))}${path.sep}${path.basename(local)}` : null;
  const buttons = useLocal ? [useLocal, 'Open Settings'] : ['Open Settings'];
  vscode.window.showErrorMessage(msg, ...buttons).then(async choice => {
    if (choice === 'Open Settings') {
      vscode.commands.executeCommand('workbench.action.openSettings', 'say.lsp.path');
    } else if (useLocal && choice === useLocal) {
      // say.lsp.path is machine-scoped, so it is saved in the user's own settings (never the workspace).
      settingPathFromButton = true;
      try {
        await vscode.workspace.getConfiguration('say').update('lsp.path', local, vscode.ConfigurationTarget.Global);
      } finally {
        settingPathFromButton = false;
      }
      vscode.window.showInformationMessage(`Say language server set to ${local}`);
      startClient(context).catch(err => vscode.window.showErrorMessage(`Failed to start Say language server: ${err.message}`));
    }
  });
}

async function startClient(context) {
  const cfg = vscode.workspace.getConfiguration('say');
  const configuredPath = cfg.get('lsp.path', 'say-lsp');
  const resolved = findLspBinary(configuredPath);

  if (!resolved) {
    showMissingLspError(configuredPath, context);
    return;
  }
  if (client) {
    return; // already running
  }

  const serverOptions = {
    command: resolved,
    args: []
  };

  const clientOptions = {
    documentSelector: [{ scheme: 'file', language: 'say' }],
    synchronize: {
      fileEvents: vscode.workspace.createFileSystemWatcher('**/*.say')
    }
  };

  client = new LanguageClient(
    'sayLanguageServer',
    'Say Language Server',
    serverOptions,
    clientOptions
  );

  client.onDidChangeState(() => {});
  context.subscriptions.push(client);
  await client.start();
}

function activate(context) {
  startClient(context).catch(err => {
    const cfg = vscode.workspace.getConfiguration('say');
    const configuredPath = cfg.get('lsp.path', 'say-lsp');
    vscode.window.showErrorMessage(
      `Failed to start Say language server ("${configuredPath}"): ${err.message}. Check "say.lsp.path" in Settings.`
    );
  });

  context.subscriptions.push(
    vscode.workspace.onDidChangeConfiguration(e => {
      if (e.affectsConfiguration('say.lsp.path') && !settingPathFromButton) {
        vscode.window.showInformationMessage(
          'Say LSP path changed. Reload window to restart the language server.',
          'Reload Window'
        ).then(choice => {
          if (choice === 'Reload Window') {
            vscode.commands.executeCommand('workbench.action.reloadWindow');
          }
        });
      }
    })
  );
}

function deactivate() {
  if (!client) {
    return undefined;
  }
  return client.stop();
}

module.exports = { activate, deactivate };
