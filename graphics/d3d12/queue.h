#pragma once

static inline int pw12_copy_command(unsigned op) {
    return op == PW12_COPY_BUFFER || op == PW12_COPY_TEXTURE || op == PW12_TRANSITION ||
           op == PW12_ALIAS_BARRIER;
}
static inline int pw12_copy_state(unsigned state) {
    return state == D3D12_RESOURCE_STATE_COMMON || state == D3D12_RESOURCE_STATE_COPY_SOURCE ||
           state == D3D12_RESOURCE_STATE_COPY_DEST;
}

static inline int pw12_queue_type(unsigned type) {
    return type == D3D12_COMMAND_LIST_TYPE_DIRECT || type == D3D12_COMMAND_LIST_TYPE_COMPUTE ||
           type == D3D12_COMMAND_LIST_TYPE_COPY;
}
static inline int pw12_compute_command(unsigned op) {
    return pw12_copy_command(op) || op == PW12_PSO || op == PW12_ROOT_CS || op == PW12_ROOT_CBV ||
           op == PW12_SET_HEAP || op == PW12_ADDRESS || op == PW12_DISPATCH || op == PW12_UAV_BARRIER ||
           op == PW12_SET_COMPUTE_TABLE || op == PW12_EXECUTE_INDIRECT || op == PW12_COMPUTE_CONSTANTS ||
           op == PW12_END_QUERY || op == PW12_RESOLVE_QUERY;
}
static inline int pw12_compute_state(unsigned state) {
    return pw12_copy_state(state) || state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS ||
           !(state & ~(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_COPY_SOURCE |
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT));
}
static inline int pw12_uav_buffer_state(unsigned state) {
    return state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS || state == D3D12_RESOURCE_STATE_COPY_DEST ||
           !(state & ~(D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
}
static inline int pw12_texture_state(unsigned kind, unsigned state) {
    return pw12_copy_state(state) || state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE ||
           state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE ||
           state == (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) ||
           (pw12_is_storage(kind) && state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) ||
           (pw12_is_target(kind) && state == D3D12_RESOURCE_STATE_RENDER_TARGET);
}
