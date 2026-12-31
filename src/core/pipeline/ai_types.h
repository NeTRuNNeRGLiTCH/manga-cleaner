#ifndef CORE_PIPELINE_AI_TYPES_H
#define CORE_PIPELINE_AI_TYPES_H

// ==========================================================
// Shared AI task types (kept dependency-free so both the UI
// and the worker threads can include this header cheaply).
// ==========================================================

// Which inpainting profile the Redrawing workflow requests from the backend.
enum class InpaintEngine {
    Auto  = 0,  // Let the backend pick the right model per masked region
    Fast  = 1,  // Fast cleaner for simple speech bubbles and flat fills
    Heavy = 2   // High-detail cleaner for complex artwork and textures
};

#endif // CORE_PIPELINE_AI_TYPES_H
