qt_add_executable(snow-draw-qt-demo
    main.cpp
    demo_window.cpp
    demo_window.h
)

target_link_libraries(snow-draw-qt-demo PRIVATE
    snow_draw_qt
)

set_target_properties(snow-draw-qt-demo PROPERTIES
    WIN32_EXECUTABLE TRUE
)
