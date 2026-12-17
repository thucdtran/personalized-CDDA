#if !defined(TILES)
// A real ncurses screen writing to /dev/null, for timing curses drawing in
// tests (tests/perf_parallel_neutral_test.cpp). Mirrors
// catacurses::init_interface (src/ncurses_def.cpp) with newterm instead of
// initscr.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#include "input.h"
#include "cata_imgui.h"
#define NCURSES_NOMACROS
#if !defined(__APPLE__)
#define NCURSES_WIDECHAR 1
#endif
#include <curses.h>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "color.h"
#include "cursesdef.h"
#include "ui_manager.h"

bool curses_devnull_open( int cols, int rows );
void curses_devnull_close();

namespace
{
FILE *devnull = nullptr;
SCREEN *term_screen = nullptr;
} // namespace

bool curses_devnull_open( int cols, int rows )
{
    setenv( "COLUMNS", std::to_string( cols ).c_str(), 1 );
    setenv( "LINES", std::to_string( rows ).c_str(), 1 );
    devnull = std::fopen( "/dev/null", "w" );
    if( devnull == nullptr ) {
        return false;
    }
    char term[] = "xterm-256color";
    term_screen = newterm( term, devnull, stdin );
    if( term_screen == nullptr ) {
        return false;
    }
    set_term( term_screen );
    catacurses::stdscr = catacurses::window( std::shared_ptr<void>( ::stdscr, []( void *const ) { } ) );
    catacurses::newscr = catacurses::window( std::shared_ptr<void>( ::newscr, []( void *const ) { } ) );
    start_color();
    if( !imclient ) {
        imclient = std::make_unique<cataimgui::client>();
    }
    init_colors();
    return true;
}

void curses_devnull_close()
{
    endwin();
    catacurses::stdscr = catacurses::window();
    catacurses::newscr = catacurses::window();
    if( term_screen != nullptr ) {
        delscreen( term_screen );
        term_screen = nullptr;
    }
    if( devnull != nullptr ) {
        std::fclose( devnull );
        devnull = nullptr;
    }
}
#pragma GCC diagnostic pop
#endif
