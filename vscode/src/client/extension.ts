/**
 * POORIA VS Code extension client: language client startup, commands,
 * status bar, and the Output channel.
 */

import * as vscode from 'vscode';
import * as path from 'path';
import * as fs from 'fs';
import {
  LanguageClient, LanguageClientOptions, ServerOptions, TransportKind,
} from 'vscode-languageclient/node';
import { locateCompiler, runProcess, CompilerInfo } from '../shared/compiler';

let client: LanguageClient | undefined;
let output: vscode.OutputChannel;
let status: vscode.StatusBarItem;
let compilerInfo: CompilerInfo | null = null;

const CONFIG = 'pooria';

function settings() {
  return vscode.workspace.getConfiguration(CONFIG);
}

function compilerConfig() {
  const roots = (vscode.workspace.workspaceFolders ?? [])
    .map((f) => f.uri.fsPath);
  return {
    customPath: settings().get<string>('compiler.path', ''),
    timeoutMs: settings().get<number>('check.timeoutMs', 10000),
    workspaceRoots: roots,
  };
}

async function refreshCompilerStatus(): Promise<CompilerInfo | null> {
  compilerInfo = await locateCompiler(compilerConfig());
  if (compilerInfo) {
    const src = compilerInfo.source === 'config' ? 'configured'
      : compilerInfo.source === 'workspace' ? 'workspace' : 'PATH';
    status.text = `$(check) por ${compilerInfo.version}`;
    status.tooltip = `POORIA compiler: ${compilerInfo.path} (${src})\nClick to change…`;
    output.appendLine(`compiler: ${compilerInfo.path} (pooria ${compilerInfo.version}, from ${src})`);
  } else {
    status.text = '$(warning) por not found';
    status.tooltip = 'POORIA compiler not found — click to select the `por` executable';
    output.appendLine('compiler: NOT FOUND — set "pooria.compiler.path" or add `por` to PATH');
  }
  return compilerInfo;
}

async function getCompiler(): Promise<CompilerInfo | null> {
  if (compilerInfo) return compilerInfo;
  return refreshCompilerStatus();
}

/**
 * Run `por` for the active file, streaming to the Output channel.
 * `preFile` goes before the file path, `postFile` after it — the CLI wants
 * `por build <file> -o <out>` (flags must not precede the file).
 */
async function runPor(
  preFile: string[],
  opts: { showOutput?: boolean; progressTitle?: string; postFile?: string[] } = {},
): Promise<number | null> {
  const editor = vscode.window.activeTextEditor;
  if (!editor || editor.document.languageId !== 'pooria') {
    void vscode.window.showErrorMessage('POORIA: open a .pooria file first.');
    return null;
  }
  const file = editor.document.uri.fsPath;
  if (editor.document.isDirty) {
    await editor.document.save();
  }
  const compiler = await getCompiler();
  if (!compiler) {
    void vscode.window.showErrorMessage(
      'POORIA: compiler `por` not found. Use "PORIA: Select Compiler Executable" or add `por` to PATH.');
    output.show(true);
    return null;
  }

  const cwd = path.dirname(file);
  const fullArgs = [...preFile, file, ...(opts.postFile ?? [])];
  output.appendLine(`$ ${compiler.path} ${fullArgs.join(' ')}`);

  const execute = () => runProcess(compiler.path, fullArgs, {
    cwd,
    timeoutMs: settings().get<number>('check.timeoutMs', 10000),
  });

  const result = opts.progressTitle
    ? await vscode.window.withProgress(
        { location: vscode.ProgressLocation.Notification, title: opts.progressTitle },
        () => execute())
    : await execute();

  if (result.stdout) output.append(result.stdout.endsWith('\n') ? result.stdout : result.stdout + '\n');
  if (result.stderr) output.append(result.stderr.endsWith('\n') ? result.stderr : result.stderr + '\n');
  if (result.timedOut) output.appendLine('error: timed out');
  if (result.error) output.appendLine(`error: ${result.error}`);
  output.appendLine(`exit code: ${result.code ?? 'killed'}`);

  if (opts.showOutput !== false && (result.code !== 0 || result.error)) {
    output.show(true);
  }
  return result.code;
}

// ---- commands -------------------------------------------------------------

async function runFile(): Promise<void> {
  await runPor(['run']);
}

async function checkFile(): Promise<void> {
  const code = await runPor(['check'], { showOutput: false });
  if (code === 0) {
    void vscode.window.showInformationMessage('POORIA: check passed — no errors.');
  }
}

async function buildFile(): Promise<void> {
  const editor = vscode.window.activeTextEditor;
  if (!editor) return;
  const out = editor.document.uri.fsPath.replace(/\.pooria$/, '.pbc');
  const compiler = await getCompiler();
  if (!compiler) return;
  await runPor(['build'], { postFile: ['-o', out], progressTitle: 'POORIA: building…' });
  if (fs.existsSync(out)) {
    void vscode.window.showInformationMessage(`POORIA: built ${path.basename(out)}`);
  }
}

async function disassembleFile(): Promise<void> {
  await runPor(['dis'], { progressTitle: 'POORIA: disassembling…' });
}

async function selectCompiler(): Promise<void> {
  const picked = await vscode.window.showOpenDialog({
    canSelectFiles: true,
    canSelectFolders: false,
    canSelectMany: false,
    openLabel: 'Select por executable',
    filters: process.platform === 'win32'
      ? { Executable: ['exe', ''] }
      : { Executable: [''] },
  });
  if (!picked?.length) return;
  const p = picked[0].fsPath;
  const probe = await runProcess(p, ['version'], { timeoutMs: 5000 });
  const m = probe.stdout.trim().match(/^pooria\s+(\S+)/);
  if (!m) {
    void vscode.window.showErrorMessage(
      `POORIA: ${path.basename(p)} is not a working por compiler (expected "pooria <version>").`);
    return;
  }
  await settings().update('compiler.path', p, vscode.ConfigurationTarget.Global);
  output.appendLine(`compiler path set to ${p}`);
  await refreshCompilerStatus();
  void vscode.window.showInformationMessage(`POORIA: using compiler ${p} (${m[1]})`);
}

async function newProject(): Promise<void> {
  const picked = await vscode.window.showOpenDialog({
    canSelectFiles: false,
    canSelectFolders: true,
    canSelectMany: false,
    openLabel: 'Create POORIA project here',
  });
  if (!picked?.length) return;
  const dir = picked[0].fsPath;

  const mainPath = path.join(dir, 'main.pooria');
  const helpersPath = path.join(dir, 'helpers.pooria');
  if (fs.existsSync(mainPath) || fs.existsSync(helpersPath)) {
    void vscode.window.showErrorMessage('POORIA: main.pooria or helpers.pooria already exists in that folder.');
    return;
  }

  const main = `# POORIA project entry point.
use "helpers".

print(greet("world")).
print("square(7) = " + to_text(square(7))).
`;
  const helpers = `# Shared helpers for this project.

# Greet someone by name.
function greet(name as Text) as Text
  return "hello, " + name + "!".
end

# Square an integer.
function square(n as Int) as Int
  return n * n.
end
`;
  fs.writeFileSync(mainPath, main, 'utf8');
  fs.writeFileSync(helpersPath, helpers, 'utf8');

  const doc = await vscode.workspace.openTextDocument(mainPath);
  await vscode.window.showTextDocument(doc);

  // validate with the real compiler when available
  const compiler = await getCompiler();
  if (compiler) {
    const res = await runProcess(compiler.path, ['check', mainPath], {
      cwd: dir, timeoutMs: 10000,
    });
    if (res.code === 0) {
      void vscode.window.showInformationMessage('POORIA: project created and verified with `por check`.');
    } else {
      output.append(res.stderr);
      output.show(true);
      void vscode.window.showWarningMessage('POORIA: project created, but `por check` reported errors (see Output).');
    }
  }
}

function openDocumentation(): void {
  void vscode.env.openExternal(vscode.Uri.parse(
    'https://github.com/xpoorib/pooria-language/blob/main/spec/POORIA.md'));
}

function showOutput(): void {
  output.show(true);
}

async function restartServer(): Promise<void> {
  if (client) {
    await client.stop();
    await client.start();
    void vscode.window.showInformationMessage('POORIA: language server restarted.');
  }
}

// ---- activation -----------------------------------------------------------

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  output = vscode.window.createOutputChannel('POORIA');
  status = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Right, 100);
  status.command = 'pooria.selectCompiler';
  status.text = '$(loading~spin) por';
  status.show();
  context.subscriptions.push(output, status);

  const serverModule = context.asAbsolutePath(path.join('out', 'server', 'server.js'));
  const serverOptions: ServerOptions = {
    run: { module: serverModule, transport: TransportKind.ipc },
    debug: { module: serverModule, transport: TransportKind.ipc, options: { execArgv: ['--nolazy', '--inspect=6009'] } },
  };
  const clientOptions: LanguageClientOptions = {
    documentSelector: [{ scheme: 'file', language: 'pooria' }],
    synchronize: {
      fileEvents: vscode.workspace.createFileSystemWatcher('**/*.pooria'),
      configurationSection: CONFIG,
    },
    outputChannel: output,
  };
  client = new LanguageClient('pooria', 'POORIA Language Server', serverOptions, clientOptions);
  void client.start();
  context.subscriptions.push({ dispose: () => { void client?.stop(); } });

  const register = (id: string, fn: () => unknown): void => {
    context.subscriptions.push(vscode.commands.registerCommand(id, fn));
  };
  register('pooria.runFile', runFile);
  register('pooria.checkFile', checkFile);
  register('pooria.buildFile', buildFile);
  register('pooria.disassembleFile', disassembleFile);
  register('pooria.selectCompiler', selectCompiler);
  register('pooria.newProject', newProject);
  register('pooria.openDocumentation', openDocumentation);
  register('pooria.showOutput', showOutput);
  register('pooria.restartServer', restartServer);

  context.subscriptions.push(vscode.workspace.onDidChangeConfiguration(async (e) => {
    if (e.affectsConfiguration(CONFIG)) await refreshCompilerStatus();
  }));

  output.appendLine(`POORIA extension activated (vscode ${vscode.version})`);
  void refreshCompilerStatus();
}

export function deactivate(): void {
  // stop is handled by the subscription registered in activate()
}
