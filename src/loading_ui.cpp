#include "loading_ui.h"

#include <chrono>
#include <mutex>
#include <optional>
#include <vector>

#include "background_load.h"

#include "cached_options.h"
#include "debug.h"
#include "input.h"
#include "options.h"
#include "output.h"
#include "text_snippets.h"
#include "ui_manager.h"

#if defined(TILES)
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui/imgui.h"
#undef IMGUI_DEFINE_MATH_OPERATORS
#include "mod_manager.h"
#include "path_info.h"
#include "sdltiles.h"
#include "sdl_wrappers.h"
#include "cata_imgui.h"
#include "text_snippets.h"
#include "worldfactory.h"
#else
#include "cursesdef.h"
#endif // TILES

namespace
{
struct ui_state {
    ui_adaptor *ui;
    background_pane *bg;
#ifdef TILES
    ImVec2 window_size;
    ImVec2 splash_size;
    SDL_Texture_Ptr splash;
    cata_path chosen_load_img;
    // size of the source image, kept to refit it when the screen or fonts change
    int img_w = 0;
    int img_h = 0;
#else
    size_t splash_width = 0;
    std::vector<std::string> splash;
    std::string blanks;
#endif
    float hint_height;
    float loading_msg_height;
    // height of all the text that will be shown below the splash screen, tip + loading msg
    float text_height;
    // if screen resolution is large enough, we will increase the size of snippet text by 1.5x
    bool large_hint_size;
    // actual tip we generated from the tip list
    std::string tip;
    std::string context;
    std::string step;
};
} // namespace

static ui_state *gLUI = nullptr;

static void redraw()
{
#ifdef TILES
    ImGui::SetNextWindowSize( ImGui::GetMainViewport()->Size );
    ImGui::SetNextWindowPos( {0, 0}, ImGuiCond_Always );
    ImGui::PushStyleVar( ImGuiStyleVar_WindowBorderSize, 0.0f );
    if( ImGui::Begin( "Loading…", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings ) ) {

        const float width = ImGui::GetContentRegionAvail().x;

        // image
        const float center_x = ImGui::GetMainViewport()->Size.x / 2;
        const float image_start_pos_x = center_x - ( gLUI->splash_size.x / 2 );
        ImGui::SetCursorPosX( image_start_pos_x );
        if( gLUI->splash && gLUI->splash_size.x > 0.0f ) {
            ImGui::Image( reinterpret_cast<ImTextureID>( gLUI->splash.get() ), gLUI->splash_size );
        }

        // hint
        ImGui::SetCursorPosY( ImGui::GetWindowHeight() - gLUI->text_height );
        if( gLUI->large_hint_size ) {
            cataimgui::PushGuiFont1_5x();
        }
        const float tip_width = cataimgui::get_string_width( gLUI->tip );
        // center align
        ImGui::SetCursorPosX( std::max( ( width / 2.f ) - ( tip_width / 2.f ),
                                        ImGui::GetStyle().WindowPadding.x ) );
        const std::string hint = string_format( "%s", colorize( gLUI->tip, c_cyan ) );

        cataimgui::draw_colored_text( hint, width );
        if( gLUI->large_hint_size ) {
            cataimgui::PopGuiFont1_5x();
        }

        // loading msg
        ImGui::SetCursorPosY( ImGui::GetWindowHeight() - gLUI->loading_msg_height );
        // somewhat arbitrary centering of loading msg
        // hardcoded so it will not jump around depending on the step
        const float loading_msg_pos_x = center_x - cataimgui::get_string_width( "Loading files: " );
        ImGui::SetCursorPosX( loading_msg_pos_x );
        const std::string loading_msg = string_format( "%s %s", gLUI->context, gLUI->step );
        cataimgui::draw_colored_text( loading_msg, ImGui::GetContentRegionAvail().x );
    }
    ImGui::End();
    ImGui::PopStyleVar();

#else
    point cursor( ( TERMX - static_cast<int>( gLUI->splash_width ) ) / 2, 0 );
    nc_color white = c_white;
    for( const std::string &line : gLUI->splash ) {
        if( !line.empty() && line[0] == '#' ) {
            continue;
        }
        print_colored_text( catacurses::stdscr, cursor, white,
                            white, line );
        cursor.y++;
    }
    mvwprintz( catacurses::stdscr, point( 0, TERMY - 1 ), c_black, gLUI->blanks );
    center_print( catacurses::stdscr, TERMY - 1, c_white, string_format( "%s %s",
                  gLUI->context.c_str(), gLUI->step.c_str() ) );
#endif
}

#ifdef TILES
static void layout()
{
    // padding will eat some of it, but we cannot access padding without imgui window
    // so eyeball a bit off the main viewport to compensate
    const ImVec2 screen_size = ImGui::GetMainViewport()->Size * 0.98f;

    // if our screen space is at least twice as large as minimal, we will use 1.5x font size
    gLUI->large_hint_size = cataimgui::min_screen_res_y * 2.f < screen_size.y;

    // calculate hint_height maybe with increased font
    // ideally it would use proper ImGui::PopFont(), but it requires imgui window, which we do not have here
    // so we just eyeball it to be 1.6x bigger than normal-sized string
    if( gLUI->large_hint_size ) {
        gLUI->hint_height = cataimgui::get_string_height( gLUI->tip, screen_size.x ) * 1.6f;
    } else {
        gLUI->hint_height = cataimgui::get_string_height( gLUI->tip, screen_size.x );
    }

    // no matter the size, loading message always fit in 1 line,
    // so just use dummy line to calculate its height
    gLUI->loading_msg_height = cataimgui::get_string_height( " ", 0 );

    gLUI->text_height = gLUI->hint_height + gLUI->loading_msg_height;

    // calculate max size of image, decreasing it by the size of text below
    const ImVec2 max_img_size = { screen_size.x, screen_size.y - gLUI->text_height };
    if( gLUI->img_w <= 0 || gLUI->img_h <= 0 || max_img_size.x <= 0.0f || max_img_size.y <= 0.0f ) {
        // no room left above the text, or no image
        gLUI->splash_size = ImVec2();
    } else {
        // preserve aspect ratio by finding the longest **relative** side and scaling both sides by its ratio to max_img_size
        // scales both "up" and "down"
        float width_ratio = static_cast<float>( gLUI->img_w ) / max_img_size.x;
        float height_ratio = static_cast<float>( gLUI->img_h ) / max_img_size.y;
        float longest_side_ratio = width_ratio > height_ratio ? width_ratio : height_ratio;
        gLUI->splash_size = { static_cast<float>( gLUI->img_w ) / longest_side_ratio,
                              static_cast<float>( gLUI->img_h ) / longest_side_ratio
                            };
    }
    gLUI->window_size = gLUI->splash_size + ImVec2{ 0.0f, 2.0f * ImGui::GetTextLineHeightWithSpacing() };
}
#endif

static void resize()
{
#ifdef TILES
    layout();
#endif
}

namespace
{

// The random parts of a loading screen.  Kept apart from creating the screen so that a
// background data load (background_load.h), which shows no screen, still makes the
// same random choices at the same point as a load in the foreground.
struct screen_choice {
#ifdef TILES
    std::string tip;
    cata_path image;
#else
    std::string title_path;
#endif
};

screen_choice choose_screen()
{
    screen_choice c;
#ifdef TILES
    c.tip = SNIPPET.random_from_category( "tip" ).value_or( translation() ).translated();

    // get image
    std::vector<cata_path> imgs;
    std::vector<mod_id> &active_mod_list = world_generator->active_world->active_mod_order;
    bool only_mod_loading_screens = false;
    for( mod_id &some_mod : active_mod_list ) {
        // We haven't migrated mods yet
        // TODO: Move mod migration before this function?
        if( !some_mod.is_valid() ) {
            continue;
        }
        const MOD_INFORMATION &mod = *some_mod;
        if( mod.disable_other_loading_screens ) {  // Clear any already loaded screens, use only from the mod that has asked for this behaviour in the modinfo.
            only_mod_loading_screens = true;
            imgs.clear();
        }
        for( const std::string &img_name : mod.loading_images ) {
            // There may be more than one file matching the name, so we need to get all of them
            for( cata_path &img_path : get_files_from_path( img_name, mod.path, true ) ) {
                imgs.emplace_back( img_path );
            }
        }
        if( only_mod_loading_screens ) {
            break;
        }
    }
    if( imgs.empty() ||
        !only_mod_loading_screens ) { // No modded screens available or not disabled in the mods, so let's add vanilla ones.
        const std::string img_name_pattern = "loading_img";
        const cata_path load_screens_directory = PATH_INFO::gfxdir() / "loading_screens";
        for( cata_path &img_path : get_files_from_path( img_name_pattern, load_screens_directory, true ) ) {
            imgs.emplace_back( img_path );
        }
    }
    c.image = random_entry( imgs );
#else
    c.title_path = PATH_INFO::title( get_holiday_from_time() );
#endif
    return c;
}

// A background load's screen: chosen on the worker at its first show(), as the
// foreground would; written by the worker only, read on the main thread after it ends.
bool worker_screen_open = false;
screen_choice worker_screen;
// Set when a background load's result is used: the next screen reuses its choice, as
// the foreground load's screen would still be open.
std::optional<screen_choice> adopted_screen;

// What the worker is loading, for the main thread to show while the menu waits for
// it (show_background_progress()).  Written by the worker, read on the main thread.
struct worker_progress_t {
    std::mutex m;
    std::string context;
    std::string step;
    std::optional<screen_choice> screen;
    // bumped whenever the worker opens a new screen
    int screen_generation = 0;
};

worker_progress_t &worker_progress()
{
    static worker_progress_t p;
    return p;
}

// The screen generation the main thread's progress screen shows.
int shown_screen_generation = -1;

} // namespace

void loading_ui::background_load_started()
{
    worker_progress_t &p = worker_progress();
    std::lock_guard<std::mutex> lock( p.m );
    p.context.clear();
    p.step.clear();
    p.screen.reset();
    ++p.screen_generation;
}

void loading_ui::background_load_finished( bool used )
{
    if( used && worker_screen_open ) {
        adopted_screen = worker_screen;
    }
    worker_screen_open = false;
}

static void update_state( const std::string &context, const std::string &step,
                          const std::optional<screen_choice> &shown_choice = std::nullopt,
                          bool use_shown_choice = false )
{
    if( gLUI == nullptr ) {
        gLUI = new struct ui_state;
        gLUI->bg = new background_pane;
        gLUI->ui = new ui_adaptor;
        gLUI->ui->is_imgui = true;
        gLUI->ui->on_redraw( []( ui_adaptor & ) {
            redraw();
        } );
        gLUI->ui->on_screen_resize( []( ui_adaptor & ) {
            resize();
        } );

        using setup_clock = std::chrono::steady_clock;
        const setup_clock::time_point t0 = setup_clock::now();
        const bool adopted = !use_shown_choice && adopted_screen.has_value();
        // A progress screen for a background load shows the worker's choice (none
        // yet: no image or tip); choosing here would draw random numbers.
        const screen_choice choice = use_shown_choice ? shown_choice.value_or( screen_choice() ) :
                                     adopted_screen ? *adopted_screen : choose_screen();
        if( !use_shown_choice ) {
            adopted_screen.reset();
        }
        const setup_clock::time_point t1 = setup_clock::now();
#ifdef TILES
        gLUI->tip = choice.tip;
        gLUI->chosen_load_img = choice.image;
        SDL_Surface_Ptr surf;
        if( !choice.image.get_relative_path().empty() ) {
            surf = load_image( from_u8string( gLUI->chosen_load_img.generic_u8string() ).c_str() );
        }
        gLUI->img_w = surf ? surf->w : 0;
        gLUI->img_h = surf ? surf->h : 0;
        const setup_clock::time_point t2 = setup_clock::now();
        if( surf && !renderer_should_abort_frame() ) {
            // Skip the upload when recovery is queued: it would invalidate the
            // texture. The splash stays absent for this load rather than uploading
            // against a renderer about to be rebuilt.
            gLUI->splash = CreateTextureFromSurface( get_sdl_renderer(), surf );
        }
        layout();
        const auto ms = []( setup_clock::time_point a, setup_clock::time_point b ) {
            return static_cast<long long>( std::chrono::duration_cast<std::chrono::milliseconds>
                                           ( b - a ).count() );
        };
        DebugLog( D_INFO, D_MAIN ) << "Load phase timings: loading screen for \"" << context <<
                                   "\": choose " << ms( t0, t1 ) << " ms" << ( adopted ? " (adopted)" : "" ) <<
                                   ", image " << ms( t1, t2 ) << " ms (" << gLUI->img_w << "x" << gLUI->img_h <<
                                   "), texture " << ms( t2, setup_clock::now() ) << " ms";
#else
        ( void ) t0;
        ( void ) t1;
        ( void ) adopted;
        std::string splash = choice.title_path.empty() ? PATH_INFO::title( get_holiday_from_time() ) :
                             choice.title_path;
        if( get_option<bool>( "ENABLE_ASCII_TITLE" ) ) {
            splash = read_whole_file( splash ).value_or( _( "Cataclysm: Dark Days Ahead" ) );
        }
        gLUI->splash = string_split( splash, '\n' );
        gLUI->blanks = std::string( TERMX, ' ' );
        for( const std::string &line : gLUI->splash ) {
            if( !line.empty() && line[0] == '#' ) {
                continue;
            }
            gLUI->splash_width = std::max( gLUI->splash_width, remove_color_tags( line ).length() );
        }
#endif
    }
    gLUI->context = std::string( context );
    gLUI->step = std::string( step );
}

void loading_ui::show( const std::string &context, const std::string &step )
{
    if( background_load::on_worker() ) {
        // Nothing is shown while loading in the background at the main menu, but the
        // screen's random choices are made as they would be (not in tests, which show
        // no screens).  The main thread shows the progress if the menu has to wait.
        worker_progress_t &p = worker_progress();
        bool opened = false;
        if( !worker_screen_open && !test_mode ) {
            worker_screen = choose_screen();
            worker_screen_open = true;
            opened = true;
        }
        std::lock_guard<std::mutex> lock( p.m );
        p.context = context;
        p.step = step;
        if( opened ) {
            p.screen = worker_screen;
            ++p.screen_generation;
        }
        return;
    }
    if( test_mode ) {
        return;
    }
    update_state( context, step );
    drain_renderer_recovery();
    ui_manager::redraw();
    refresh_display();
    inp_mngr.pump_events();
}

std::string loading_ui::background_progress_text()
{
    worker_progress_t &p = worker_progress();
    std::lock_guard<std::mutex> lock( p.m );
    return p.context + " " + p.step;
}

void loading_ui::show_background_progress()
{
    std::string context;
    std::string step;
    std::optional<screen_choice> choice;
    int generation = 0;
    {
        worker_progress_t &p = worker_progress();
        std::lock_guard<std::mutex> lock( p.m );
        context = p.context;
        step = p.step;
        choice = p.screen;
        generation = p.screen_generation;
    }
    if( test_mode ) {
        return;
    }
    if( gLUI != nullptr && generation != shown_screen_generation ) {
        // the worker opened another screen (a new image and tip)
        end_background_progress();
    }
    shown_screen_generation = generation;
    update_state( context.empty() ? _( "Loading" ) : context, step, choice, true );
    drain_renderer_recovery();
    ui_manager::redraw();
    refresh_display();
    inp_mngr.pump_events();
}

void loading_ui::end_background_progress()
{
    shown_screen_generation = -1;
    done();
}

void loading_ui::done()
{
    if( background_load::on_worker() ) {
        worker_screen_open = false;
        return;
    }
    if( gLUI != nullptr ) {
#ifdef TILES
        // Need to manually clear the screen due to using direct ImGui calls
        clear_sdl_window();
#endif
        delete gLUI->ui;
        delete gLUI->bg;
        delete gLUI;
        gLUI = nullptr;
    }
}

void loading_ui::release_gpu_resources()
{
#ifdef TILES
    if( gLUI != nullptr ) {
        gLUI->splash.reset();
    }
#endif
}
