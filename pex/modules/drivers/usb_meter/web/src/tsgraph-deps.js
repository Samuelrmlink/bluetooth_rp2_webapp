// Re-exports shared tsgraph library primitives.
//
// In Node unit tests, resolves directly to web/js/libs/tsgraph/src/index.js.
// When bundled by build.mjs for js/pexui/usb_meter/index.js, esbuild rewrites
// this import to external '../../libs/tsgraph.js' so board_import.js lazy-loads
// js/libs/tsgraph.js(.gz) once and shares it across modules and peers.

export * from '../../../../../../web/js/libs/tsgraph/src/index.js';
