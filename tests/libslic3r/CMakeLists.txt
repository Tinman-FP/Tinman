get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)

# Observe the geometry backend's actual CGAL layout without duplicating its flags.
# This source is only added when the test suite is enabled.
target_sources(libslic3r_cgal PRIVATE texture_import_cgal.cpp)

add_executable(${_TEST_NAME}_tests
    ${_TEST_NAME}_tests.cpp
    test_3mf.cpp
    test_amf.cpp
    # Round-trip seam metadata and active/dormant volume settings in both formats.
    test_precise_seam_3mf.cpp
    # PrusaSlicer 3.x projects: parts, settings, beds and painting from hand-built files.
    test_prusa3_3mf.cpp
    test_rocket_3mf.cpp
    # Pure perimeter extraction is independent of Print/Layer fixtures.
    test_precise_seam.cpp
    # Contour correspondence is pure geometry; Print integration stays in fff_print.
    test_seam_contour.cpp
    test_aabbindirect.cpp
    test_appconfig.cpp
    test_starred_settings.cpp
    test_arachne_walls.cpp
    test_arrange.cpp
    test_assemble_list.cpp
    test_bambu_networking.cpp
    test_belt_brim.cpp
    test_buildvolume.cpp
    # The adaptive pressure advance test: its patterns, its readings and its check tower's bands.
    test_adaptive_pa_test.cpp
    test_calib.cpp
    test_clipper_offset.cpp
    test_clipper_utils.cpp
    test_cut_connectors.cpp
    test_config.cpp
    test_config_variant_expansion.cpp
    test_locales_utils.cpp
    test_drc.cpp
    test_binary_gcode.cpp
    test_gcodereader.cpp
    test_toolordering_nozzle_group.cpp
    test_parallel_resolve.cpp
    test_preset_bundle_loading.cpp
    test_preset_collection.cpp
    test_preset_setting_id.cpp
    test_tinman_machine_profile_contract.cpp
    test_tinman_hardware_catalog.cpp
    test_config_resolution_trace.cpp
    test_filament_selection.cpp
    test_fibreseek_materials.cpp
    test_preset_transfer.cpp
    test_physical_printer_recovery.cpp
    test_physical_profile_scope.cpp
    test_profile_scope_save.cpp
    test_profile_scope_migration.cpp
    test_project_copy_fallback.cpp
    test_project_preset_recovery.cpp
    test_project_backups.cpp
    test_cloud_preset_recovery.cpp
    test_cloud_preset_removal.cpp
    test_cloud_profile_snapshot.cpp
    test_layer_range_recovery.cpp
    test_preset_diff.cpp
    test_publish_settings.cpp
    test_vendor_cache.cpp
    test_local_vendor_presets.cpp
    test_preset_options.cpp
    test_edge_grid.cpp
    test_elephant_foot_compensation.cpp
    test_exclusion_volumes.cpp
    test_fill_corner_smoothing.cpp
    test_filament_mixer.cpp
    test_fill_plane_path.cpp
    test_adaptive_infill_field.cpp
    test_fibreseek_route_planner.cpp
    test_fibreseek_route_coupons.cpp
    test_geometry.cpp
    test_measure.cpp
    test_kdtree.cpp
    test_lightning.cpp
    test_imex_arrange.cpp
    test_imex_helpers.cpp
    test_imex_zones.cpp
    test_multimaterial_segmentation.cpp
    test_placeholder_parser.cpp
    test_png_read_write.cpp
    test_polygon.cpp
    test_mutable_polygon.cpp
    test_mutable_priority_queue.cpp
    test_minimum_spanning_tree.cpp
    test_nozzle_volume_type.cpp
    test_obj.cpp
    test_step.cpp
    test_stl.cpp
    test_triangle_selector.cpp
    test_meshboolean.cpp
    test_mesh_repair.cpp
    test_trianglemesh_slicer.cpp
    test_marchingsquares.cpp
    test_lay_on_face.cpp
    test_model.cpp
    test_utils.cpp
    test_miniz_extension.cpp
    test_timeutils.cpp
    test_semver.cpp
    test_voronoi.cpp
    test_wipe_tower_estimate.cpp
    test_wipe_tower.cpp
    test_wipe_path.cpp
    test_slicing.cpp
    test_optimizers.cpp
    test_ordering_strategies.cpp
    test_parameter_utils.cpp
    test_shortest_path.cpp
    # test_png_io.cpp
    test_indexed_triangle_set.cpp
    test_connected_bodies.cpp
    test_texture_displacement.cpp
    test_texture_import.cpp
    test_instance_lock.cpp
    ../libnest2d/printer_parts.cpp
    )

if (SLIC3R_CAD)
    target_sources(${_TEST_NAME}_tests PRIVATE
        test_caddocument.cpp
        test_sketchconstraints.cpp
        test_sketchedit.cpp
        test_sketchprofile.cpp
        test_sketchimport.cpp
        test_sketchinference.cpp
        test_slvs_constraints.cpp)
endif ()

if (TARGET OpenVDB::openvdb)
    target_sources(${_TEST_NAME}_tests PRIVATE test_hollowing.cpp)
endif()

# libslic3r links Draco privately; test_drc.cpp encodes its own fixtures.
find_package(Draco REQUIRED)
find_package(LibBGCode REQUIRED COMPONENTS Convert)
target_link_libraries(${_TEST_NAME}_tests test_common libslic3r draco::draco LibBGCode::bgcode_convert Catch2::Catch2WithMain)
target_include_directories(${_TEST_NAME}_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
if (SLIC3R_PCH AND NOT SLIC3R_SYNTAXONLY)
    add_precompiled_header(${_TEST_NAME}_tests ${CMAKE_SOURCE_DIR}/src/libslic3r/pchheader.hpp FORCEINCLUDE)
endif ()

set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

orcaslicer_copy_test_dlls()

orcaslicer_discover_tests(${_TEST_NAME}_tests)
