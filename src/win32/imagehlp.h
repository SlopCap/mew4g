#pragma once

// Builtin imagehlp.dll (legacy symbol walking; all queries report no symbol).
void imagehlp_init(void);
// faultrep.dll crash-report entry point (reports "handled" without a dump).
void faultrep_init(void);
