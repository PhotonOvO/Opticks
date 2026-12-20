#pragma once
#include "TileDeferredPass.h"

namespace demo {
struct TileDeferredFeature {
    TileDeferredPass scope;
    void schedule(PassExecutor& graph, const LocalSurfacePhase& geometry,const LocalReadPhase& light) {
        scope.bind(geometry,light);
        graph.addPass(scope);
    }
};
}
