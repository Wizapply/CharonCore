#pragma once

// Filament の gltfio ライブラリは外部リンケージの cgltf の実装を自分で持つので、
// ここで素の CGLTF_IMPLEMENTATION を書くとリンク時にぶつかる（LNK2005）。
// 無名名前空間も効かない: cgltf の宣言は extern "C" のブロックの中にあり、
// 名前空間に関係なく C リンケージのまま。そこでこの写しは、公開されている
// cgltf の関数を全部マクロで wiz_ 付きの名前に変える - マクロは宣言・実装・
// 下の呼び出し側をそろって書き換えるので、できたシンボルは gltfio のものと
// ぶつからない。一覧は cgltf.h v1.14 の宣言部から作った。固定している版が
// 変わったら作り直す。
#define cgltf_accessor_index wiz_cgltf_accessor_index
#define cgltf_accessor_read_float wiz_cgltf_accessor_read_float
#define cgltf_accessor_read_index wiz_cgltf_accessor_read_index
#define cgltf_accessor_read_uint wiz_cgltf_accessor_read_uint
#define cgltf_accessor_unpack_floats wiz_cgltf_accessor_unpack_floats
#define cgltf_accessor_unpack_indices wiz_cgltf_accessor_unpack_indices
#define cgltf_animation_channel_index wiz_cgltf_animation_channel_index
#define cgltf_animation_index wiz_cgltf_animation_index
#define cgltf_animation_sampler_index wiz_cgltf_animation_sampler_index
#define cgltf_buffer_index wiz_cgltf_buffer_index
#define cgltf_buffer_view_data wiz_cgltf_buffer_view_data
#define cgltf_buffer_view_index wiz_cgltf_buffer_view_index
#define cgltf_calc_size wiz_cgltf_calc_size
#define cgltf_camera_index wiz_cgltf_camera_index
#define cgltf_component_size wiz_cgltf_component_size
#define cgltf_copy_extras_json wiz_cgltf_copy_extras_json
#define cgltf_decode_string wiz_cgltf_decode_string
#define cgltf_decode_uri wiz_cgltf_decode_uri
#define cgltf_free wiz_cgltf_free
#define cgltf_image_index wiz_cgltf_image_index
#define cgltf_light_index wiz_cgltf_light_index
#define cgltf_load_buffer_base64 wiz_cgltf_load_buffer_base64
#define cgltf_load_buffers wiz_cgltf_load_buffers
#define cgltf_material_index wiz_cgltf_material_index
#define cgltf_mesh_index wiz_cgltf_mesh_index
#define cgltf_node_index wiz_cgltf_node_index
#define cgltf_node_transform_local wiz_cgltf_node_transform_local
#define cgltf_node_transform_world wiz_cgltf_node_transform_world
#define cgltf_num_components wiz_cgltf_num_components
#define cgltf_parse wiz_cgltf_parse
#define cgltf_parse_file wiz_cgltf_parse_file
#define cgltf_result wiz_cgltf_result
#define cgltf_sampler_index wiz_cgltf_sampler_index
#define cgltf_scene_index wiz_cgltf_scene_index
#define cgltf_skin_index wiz_cgltf_skin_index
#define cgltf_texture_index wiz_cgltf_texture_index
#define cgltf_validate wiz_cgltf_validate
// 実装（CGLTF_IMPLEMENTATION）を持つのは physics/MeshCollision.cpp の 1 か所だけ。他の
// .cpp はこのヘッダの後に <cgltf.h> を含めれば、同じ wiz_ 付きの関数を呼べる。
