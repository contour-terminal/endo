import * as vscode from "vscode";
import {
  LanguageClient,
  LanguageClientOptions,
  Location,
  Position,
  ServerOptions,
  Trace,
} from "vscode-languageclient/node";

let client: LanguageClient | undefined;

/** Resolve the endo binary path from settings, defaulting to "endo" (PATH lookup). */
function getEndoPath(): string {
  return vscode.workspace.getConfiguration("endo").get<string>("path", "endo");
}

/** Shows the places behind a code lens. The server sends them in the form of the protocol. */
async function showReferences(
  uri: string,
  position: Position,
  locations: Location[]
): Promise<void> {
  if (!client) {
    return;
  }
  const converter = client.protocol2CodeConverter;
  await vscode.commands.executeCommand(
    "editor.action.showReferences",
    converter.asUri(uri),
    converter.asPosition(position),
    locations.map((location) => converter.asLocation(location))
  );
}

export async function activate(
  context: vscode.ExtensionContext
): Promise<void> {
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

    context.subscriptions.push(
      vscode.commands.registerCommand("endo.showReferences", showReferences)
    );

    client.start();
  }

  // There is no debugger for now: https://github.com/contour-terminal/endo/issues/207
}

export async function deactivate(): Promise<void> {
  if (client) {
    await client.stop();
  }
}
