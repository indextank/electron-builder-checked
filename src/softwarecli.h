#pragma once

// CLI entry point for the software detection / upgrade commands:
//   electron-builder-checked --cli software <list|ignore|unignore|upgrade|config-init|config-path> [options]
// Returns the process exit code.
int RunSoftwareCliCommand(int argc, wchar_t** argv);
