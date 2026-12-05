// tetopath front-end include fixture (design/65 F1).
//
// Included by tests/osl_frontend_smoke.cpp through both quote and angle
// resolution. The macro and helper function are part of the golden checks.
#ifndef TETOPATH_FRONTEND_DECLS_H
#define TETOPATH_FRONTEND_DECLS_H

#define FRONTEND_SCALE 2.5

float frontend_helper(float x) { return x * FRONTEND_SCALE; }

#endif  // TETOPATH_FRONTEND_DECLS_H
