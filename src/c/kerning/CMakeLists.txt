add_library(kerning STATIC
  glyphoutline.c
  kerning_pairs.c
  kerning.c
  outline_gap.c
  outline_hull.c
)
target_link_libraries(kerning PRIVATE
  psdtoolkit_intf
  ovbase
)

add_executable(kerning_test
  outline_gap.c
  outline_hull.c
  kerning_test.c
)
target_link_libraries(kerning_test PRIVATE
  psdtoolkit_intf
  ovbase
)
add_test(NAME kerning_test COMMAND kerning_test)
