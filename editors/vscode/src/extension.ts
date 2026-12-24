import * as vscode from "vscode";
import {
  LanguageClient,
  LanguageClientOptions,
  ServerOptions,
  Trace,
} from "vscode-languageclient/node";

let client: LanguageClient | undefined;

/** Resolve the endo binary path from settings, defaulting to "endo" (PATH lookup). */
function getEndoPath(): string {
  return vscode.workspace.getConfiguration("endo").get<string>("path", "endo");
}

export async function activate(): Promise<void> {
  // --- LSP Client ---
  const lspEnabled = vscode.workspace
    .getConfiguration("endo")
    .get<boolean>("lsp.enable", true);

  if (lspEnabled) {
    const serverOptions: ServerOptions = {
      command: getEndoPath(),
      args: ["--lsp"],
    };

    const clientOptions: LanguageClientOptions = {
      documentSelector: [{ scheme: "file", language: "endo" }],
      synchronize: {
        fileEvents: vscode.workspace.createFileSystemWatcher("**/*.endo"),
      },
    };

    client = new LanguageClient(
      "endo",
      "Endo Language Server",
      serverOptions,
      clientOptions
    );

    const traceLevel = vscode.workspace
      .getConfiguration("endo")
      .get<string>("lsp.trace", "off");
    if (traceLevel !== "off") {
      client.setTrace(
        traceLevel === "verbose" ? Trace.Verbose : Trace.Messages
      );
    }

    client.start();
  }

  // There is no debugger for now: https://github.com/contour-terminal/endo/issues/207
}

export async function deactivate(): Promise<void> {
  if (client) {
    await client.stop();
  }
}
