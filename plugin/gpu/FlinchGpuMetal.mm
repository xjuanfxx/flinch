// FlinchGpuMetal.mm — Metal backend (macOS, Apple Silicon and Intel).
//
// The kernels are compiled from source when the device is set up. Built with ARC.
#include "FlinchGpu.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <initializer_list>
#include <string>

#include "flinch_kernels_metal.h"  // generated: kFlinchMetalSource

namespace flinch::gpu {
namespace {

class MetalBackend final : public Backend {
public:
    MetalBackend(id<MTLDevice> device, id<MTLCommandQueue> queue) : device_(device), queue_(queue) {}

    bool init(std::string& message) {
        @autoreleasepool {
            NSError* error = nil;
            NSString* source = [NSString stringWithUTF8String:kFlinchMetalSource];
            id<MTLLibrary> library = [device_ newLibraryWithSource:source options:nil error:&error];
            if (!library) {
                message = "Metal kernels failed to compile";
                if (error) {
                    NSLog(@"Flinch: %@", error.localizedDescription);
                    message += ": " + std::string(error.localizedDescription.UTF8String);
                }
                return false;
            }
            geometry_ = pipeline(library, @"flinch_geometry");
            blur_ = pipeline(library, @"flinch_blur");
            glow_ = pipeline(library, @"flinch_glow");
            finish_ = pipeline(library, @"flinch_finish");
            const bool built = geometry_ && blur_ && glow_ && finish_;
            if (!built) message = "Metal pipelines failed to build";
            return built;
        }
    }

    bool geometry(void* src, void* dst, const FlinchGeoParams& p) override {
        return run(geometry_, {src, dst}, &p, sizeof(p), p.out_w, p.out_h);
    }
    bool blur(void* src, void* dst, const FlinchBlurParams& p) override {
        return run(blur_, {src, dst}, &p, sizeof(p), p.w, p.h);
    }
    bool glow(void* src, void* halo, void* dst, const FlinchGlowParams& p) override {
        return run(glow_, {src, halo, dst}, &p, sizeof(p), p.w, p.h);
    }
    bool finish(void* geo, void* blurred, void* dst, const FlinchFinishParams& p) override {
        return run(finish_, {geo, blurred, dst}, &p, sizeof(p), p.w, p.h);
    }

private:
    id<MTLComputePipelineState> pipeline(id<MTLLibrary> library, NSString* name) {
        id<MTLFunction> fn = [library newFunctionWithName:name];
        if (!fn) return nil;
        NSError* error = nil;
        return [device_ newComputePipelineStateWithFunction:fn error:&error];
    }

    bool run(id<MTLComputePipelineState> state, std::initializer_list<void*> buffers, const void* params,
             size_t params_size, int w, int h) {
        @autoreleasepool {
            id<MTLCommandBuffer> commands = [queue_ commandBuffer];
            id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
            [encoder setComputePipelineState:state];
            NSUInteger index = 0;
            for (void* buffer : buffers) {
                [encoder setBuffer:(__bridge id<MTLBuffer>)buffer offset:0 atIndex:index++];
            }
            [encoder setBytes:params length:params_size atIndex:index];
            const NSUInteger tw = state.threadExecutionWidth;
            const NSUInteger th = std::max<NSUInteger>(1, state.maxTotalThreadsPerThreadgroup / tw);
            const MTLSize group = MTLSizeMake(tw, th, 1);
            const MTLSize groups = MTLSizeMake((NSUInteger(w) + tw - 1) / tw, (NSUInteger(h) + th - 1) / th, 1);
            [encoder dispatchThreadgroups:groups threadsPerThreadgroup:group];
            [encoder endEncoding];
            [commands commit];
            return commands.error == nil;
        }
    }

    id<MTLDevice> device_;
    id<MTLCommandQueue> queue_;
    id<MTLComputePipelineState> geometry_ = nil, blur_ = nil, glow_ = nil, finish_ = nil;
};

}  // namespace

std::unique_ptr<Backend> make_metal(void* device, void* queue, std::string& error) {
    if (!device || !queue) {
        error = "no Metal device";
        return nullptr;
    }
    auto backend = std::make_unique<MetalBackend>((__bridge id<MTLDevice>)device, (__bridge id<MTLCommandQueue>)queue);
    if (!backend->init(error)) return nullptr;
    return backend;
}

}  // namespace flinch::gpu
