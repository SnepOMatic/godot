/**************************************************************************/
/*  deko3d_selftest.h                                                     */
/**************************************************************************/

#ifndef DEKO3D_SELFTEST_H
#define DEKO3D_SELFTEST_H

// Milestone-1 bring-up test (uam on device + deko3d draw/present).
// Returns 0 on success. Must run before Godot creates its GL context.
int deko3d_selftest_run();

#endif // DEKO3D_SELFTEST_H
