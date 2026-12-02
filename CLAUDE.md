# CircuitAI (zk branch): conventions

## Logging

- Use `circuit->DLOG(...)` for every feature, tuning or debug line (anything that repeats during a game, and config
  summaries). DLOG prints only while behaviour.json `"debug_log"` is true, and the compiler checks its printf format.
- Use `circuit->LOG(...)` only for lines a release must keep: startup and config-load lines, `CONFIG` warnings,
  errors and exceptions.
- Public chat (`SendTextMessage`) and map labels (`AddPoint`) for testing must also be off unless
  `circuit->IsDebugLog()` is true.
- Work done only to build log text (sorting, report strings) goes inside `if (circuit->IsDebugLog())`.
