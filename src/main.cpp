#include "Sorters/baseImageSorter.hpp"
#include "cli.hpp"
#include "imageData.hpp"
#include "sortTask.hpp"
#include "stb_image.h"
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_video.h>
#include <algorithm>
#include <sui/config.hpp>
#include <sui/cursorManager.hpp>
#include <sui/init.hpp>
#include <sui/logger.hpp>

#include "gui.hpp"
#include "timer.hpp"

#include <cstdint>
#include <getopt.h>
#include <print>
#include <stdexcept>

int get_hue_from_rgb(unsigned char r, unsigned char g, unsigned char b);

void usage(const std::string &progname)
{
  std::println(stderr, R"(Usage: {} <infile> [OPTIONS]
    OPTIONAL:
        --hue       | -h <min>[:<max>]          Hue threshold.
        --direction | -d <direction>            Direction to sort in. E.g. ttb, btt, ltr, rtl.
        --outfile   | -o <file>                 Output file name. Ending specifies filetype.
        --gui       | -g                        Activates graphical user interface.
        --log-level <level>                     Takes comma-separated log-levels:
                                                    debug, info, warn, error, all
        --verbose   | -v                        Sets log level to "all"
        --help                                  Show this help message.
)",
               progname);
}

int gui_mode(const char *infile, const std::string &log_levels);

enum class APP_MODE
{
  NONE,
  CLI,
  GUI,
};

const struct option long_options[] = {
    {"hue", required_argument, nullptr, 'h'},
    {"direction", required_argument, nullptr, 'd'},
    {"outfile", required_argument, nullptr, 'o'},
    {"gui", no_argument, nullptr, 'g'},
    {"log-level", required_argument, nullptr, 'l'},
    {"verbose", no_argument, nullptr, 'v'},
    {"help", no_argument, nullptr, 'H'},
    // last element
    {nullptr, 0, nullptr, 0},
};

void parse_flags(int argc, char *argv[]) {}

int main(int argc, char *argv[])
{
  int c;

  char *infile = nullptr;
  std::string outfile = "";
  std::string log_levels = "";

  int hue_min = 0;
  int hue_max = 360;

  SORT_DIRECTION sort_direction = SORT_DIRECTION::UP_DOWN;
  bool reverse_direction = false;

  APP_MODE mode = APP_MODE::CLI;

  while ((c = getopt_long(argc, argv, "gh:d:o:l:v", long_options, nullptr)) !=
         -1)
  {
    switch (c)
    {
    case 'g':
    {
      mode = APP_MODE::GUI;
      break;
    }
    case 'i':
      infile = optarg;
      break;
    case 'h':
    {
      auto res = parseHue(optarg);
      hue_min = res.first;
      hue_max = res.second;
      break;
    }
    case 'd':
    {
      std::string dir = optarg;
      // lowercase it
      std::transform(dir.begin(), dir.end(), dir.begin(),
                     [](auto c) { return std::tolower(c); });

      if (dir == "ttb")
      {
        sort_direction = SORT_DIRECTION::UP_DOWN;
      }
      else if (dir == "btt")
      {
        sort_direction = SORT_DIRECTION::UP_DOWN;
        reverse_direction = true;
      }
      else if (dir == "ltr")
      {
        sort_direction = SORT_DIRECTION::LEFT_RIGHT;
      }
      else if (dir == "rtl")
      {
        sort_direction = SORT_DIRECTION::LEFT_RIGHT;
        reverse_direction = true;
      }
      else
      {
        std::println(stderr, "Invalid sort direction!");
        return 2;
      }
      break;
    }
    case 'o':
      outfile = optarg;
      break;
    case 'l':
      log_levels = optarg;
      break;
    case 'v':
      log_levels = "all";
      break;
    case 'H':
      usage(argv[0]);
      return 0;
    default:
      usage(argv[0]);
      return 1;
    }
  }

  // setting input file to positional argument (or null)
  infile = argv[optind];

  // GUI mode (automatically, if no arguments given)
  if (mode == APP_MODE::GUI || argc == 1)
    return gui_mode(infile, log_levels);
  // END GUI

  if (!infile)
  {
    usage(argv[0]);
    return 1;
  }

  ImageData image(infile);
  SortTask task{.hue_values = {.min = hue_min, .max = hue_max},
                .sort_direction = sort_direction};
  BaseImageSorter sorter(task);

  Timer t = Timer();

  // img.sort_vertical_ttb(hue_value);
  sorter.RunTask(image, reverse_direction);

  auto duration = t.get();

  std::println("Sorting took {0}", duration);

  try
  {
    if (outfile.size() == 0)
    {
      std::string f(infile);
      auto idx = f.find_last_of('.');
      if (idx == std::string::npos)
        throw std::runtime_error("Unable to determine infile type!");
      auto file_ending = f.substr(idx);

      outfile = "output" + file_ending;
    }

    if (!image.write_to_file(outfile))
      throw std::runtime_error("Unable to save file!");
  }
  catch (std::runtime_error &e)
  {
    std::println(stderr, "{}", e.what());
    return 1;
  }

  return 0;
}

int gui_mode(const char *infile, const std::string &log_levels)
{
  uint8_t log_flags = parseLoggerFlags(log_levels);

  sui::Logger::SetMode((sui::Logger::Mode)log_flags);

  // GUI
  SDL_Window *window = nullptr;
  SDL_Renderer *renderer = nullptr;
  {
    const std::string title = "cppixelsorter";
    constexpr int width = 1200;
    constexpr int height = 600;

    if (!SDL_SetAppMetadata(title.c_str(), "0.0.1", "com.cpp.pixelsorter"))
      sui::Logger::Fatal("Unable to set metadata: {}", SDL_GetError());

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_CAMERA))
    {
      sui::Logger::Fatal("Unable to initialize SDL3");
    }
    if (!TTF_Init())
    {
      sui::Logger::Fatal("Unable to initialize SDL3_ttf");
    }
    if (!SDL_CreateWindowAndRenderer(title.c_str(), width, height,
                                     SDL_WINDOW_RESIZABLE, &window, &renderer))
    {
      sui::Logger::Fatal("Unable to create window!");
    }

    sui::Logger::Debug("starting gui");

    sui::Init(renderer, "cppixelsorter");
    Gui gui(window, renderer, width, height);

    if (infile)
    {
      gui.LoadImage(infile);
    }

    while (!gui.ShouldClose())
    {
      gui.Update();
    }
  }
  sui::Destroy();

  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);

  // important! because the Gui class is what it's, these cleanup functions
  // have to be called after it has been destroyed!
  TTF_Quit();
  SDL_Quit();
  return 0;
}
