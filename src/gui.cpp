#include "gui.hpp"
#include "Sorters/baseImageSorter.hpp"
#include "filepicker.hpp"
#include <SDL3/SDL_camera.h>
#include <SDL3/SDL_pixels.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_video.h>
#include <cstdint>
#include <sui/Colors.hpp>
#include <sui/UiManager.hpp>
#include <sui/basic/checkbox.hpp>
#include <sui/basic/textButton.hpp>
#include <sui/basic/textlabel.hpp>
#include <sui/basicTextureRect.hpp>
#include <sui/container/box.hpp>
#include <sui/dropdown.hpp>
#include <sui/logger.hpp>
#include <sui/slider.hpp>

#include "imageData.hpp"
#include "sortTask.hpp"
#include "stb_image.h"
#include "sui/layouting.hpp"
#include "timer.hpp"
#include <sui/zoomableTextureRect.hpp>

#include <SDL3/SDL.h>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "embed_data.hpp"

static void Error(const std::string &msg)
{
  sui::Logger::Fatal("Error: {} - {}", msg, SDL_GetError());
}

Gui::Gui(int width, int height, const std::string &title)
{
  if (!SDL_SetAppMetadata(title.c_str(), "0.0.1", "com.cpp.pixelsorter"))
    throw std::runtime_error(
        std::format("Unable to set metadata: {}", SDL_GetError()));

  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_CAMERA))
  {
    Error("Unable to initialize SDL3");
  }
  if (!TTF_Init())
  {
    Error("Unable to initialize SDL3_ttf");
  }
  if (!SDL_CreateWindowAndRenderer(title.c_str(), width, height,
                                   SDL_WINDOW_RESIZABLE, &m_window,
                                   &m_renderer))
  {
    Error("Unable to create window!");
  }

  // setting the window icon
  {
    auto stream = SDL_IOFromConstMem(assets_icon_png, assets_icon_png_len);
    auto icon = SDL_LoadSurface_IO(stream, true);
    SDL_SetWindowIcon(m_window, icon);
    SDL_DestroySurface(icon);
  }

  m_isRunning = true;

  m_uiManager = std::make_unique<sui::UiManager>(m_renderer, "cppixelsorter");

  // setting up filepicker callback
  m_filepicker.onSelect = [this](const std::string &filename, bool saving)
  {
    if (saving)
      SaveImage(filename);
    else
      LoadImage(filename);
  };

  // TODO: properly construct elements!
  auto hb = m_uiManager->addElement<sui::Box>();
  hb->SetSize(sui::Sizemode_t::STRETCH, sui::Sizemode_t::STRETCH);
  {
    constexpr int BUTTON_HEIGHT = 25;

    auto vb = hb->addElement<sui::Box>(sui::Layoutdirection::TOP_TO_BOTTOM);
    vb->SetSize(200, sui::Sizemode_t::STRETCH);
    vb->padding = {10, 10};
    vb->childgap = 10;

    auto load_btn = vb->addElement<sui::TextButton>("Load");
    load_btn->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
    load_btn->onLeftClick = [this]() { m_filepicker.open(); };

    auto sort_btn = vb->addElement<sui::TextButton>("Sort");
    sort_btn->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
    sort_btn->onLeftClick = std::bind(&Gui::ThreadedSort, this);

    auto save_btn = vb->addElement<sui::TextButton>("Save");
    save_btn->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
    save_btn->onLeftClick = [this]() { m_filepicker.open(true); };

    {
      auto dropdown_hbox = vb->addElement<sui::Box>();
      dropdown_hbox->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
      dropdown_hbox->childgap = 10;
      auto dropdown = dropdown_hbox->addElement<sui::Dropdown>();
      dropdown->SetSize(75, sui::Sizemode_t::STRETCH);
      dropdown->AddOption("Up/Down").AddOption("Left/Right");

      dropdown->onSelectionChange = [this](auto val)
      {
        if (val == "Up/Down")
        {
          m_sort_direction = SORT_DIRECTION::UP_DOWN;
        }
        else if (val == "Left/Right")
        {
          m_sort_direction = SORT_DIRECTION::LEFT_RIGHT;
        }
        else
        {
          return;
        }

        // run sorting (if autosort is on) when changing sort direction
        if (m_autosort)
          ThreadedSort();
      };

      m_dropdown = dropdown;
      auto chb = dropdown_hbox->addElement<sui::CheckBox>();
      chb->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
      chb->onChange = [this](bool value)
      {
        m_reverse_sorting = value;
        if (m_autosort)
          ThreadedSort();
      };

      dropdown_hbox->addElement<sui::TextLabel>("reverse?");
    }

    // camera controls
    // TODO: make it pretty(er)
    {
      auto hb = vb->addElement<sui::Box>(sui::Layoutdirection::LEFT_TO_RIGHT);
      auto tb = hb->addElement<sui::TextLabel>("Camera on ");
      tb->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
      auto cb = hb->addElement<sui::CheckBox>();
      cb->SetSize(BUTTON_HEIGHT, BUTTON_HEIGHT);
      cb->onChange = [this, weak = std::weak_ptr(tb)](bool value)
      {
        DEBUG_Camera.is_on = value;
        weak.lock()->setText(value ? "Camera on " : "Camera off");

        // wake up thread, if needed
        if (value)
        {
          m_thread_data.cv.notify_one();
        }
      };
    }

    // hue-sliders
    {
      auto minSliderBox = vb->addElement<sui::Box>();
      minSliderBox->SetSize(sui::Sizemode_t::STRETCH, sui::Sizemode_t::FIT);

      // min slider elements
      auto minSlider = minSliderBox->addElement<sui::Slider<int>>(0, 360);
      minSlider->SetSize(sui::Sizemode_t::STRETCH, 10);
      // minSlider->SetMargin({.right = 10, .left = 10});
      auto minSliderText = minSliderBox->addElement<sui::TextLabel>("Min: 0°");
      minSliderText->SetSize(65, sui::Sizemode_t::STRETCH);

      // hue texture
      {
        auto hue_box = vb->addElement<sui::Box>();
        hue_box->SetSize(sui::Sizemode_t::STRETCH, sui::Sizemode_t::FIT);
        auto huebar_texture = hue_box->addElement<sui::BasicTextureRect>();
        huebar_texture->SetSize(sui::Sizemode_t::STRETCH, BUTTON_HEIGHT);
        huebar_texture->setKeepRatio(false);
        //     .SetMargin(
        // {.top = 10, .bottom = 100});

        hue_box->addElement<sui::Box>();

        auto stream = SDL_IOFromConstMem(assets_huebar, assets_huebar_len);
        auto surf = SDL_LoadSurface_IO(stream, true);

        huebar_texture->setTexture(m_renderer, surf, SDL_SCALEMODE_LINEAR);
        // huebar_texture->SetMargin({.right = 10, .left = 10});
      }

      auto maxSliderBox = vb->addElement<sui::Box>();
      maxSliderBox->SetSize(sui::Sizemode_t::STRETCH, sui::Sizemode_t::FIT);
      auto maxSlider = maxSliderBox->addElement<sui::Slider<int>>(0, 360, 360);
      maxSlider->SetSize(sui::Sizemode_t::STRETCH, 10);
      // maxSlider->SetMargin({.right = 10, .left = 10});
      auto maxSliderText =
          maxSliderBox->addElement<sui::TextLabel>("Max: 360°");
      maxSliderText->SetSize(65, sui::Sizemode_t::STRETCH);

      std::weak_ptr<sui::TextLabel> w_minSliderText = minSliderText;
      std::weak_ptr<sui::Slider<int>> w_maxSlider = maxSlider;

      // capturing weak pointers
      minSlider->onValueChange = [this, w_minSliderText, w_maxSlider](int value)
      {
        if (auto text = w_minSliderText.lock())
          text->setText(std::format("Min: {:>3}°", value));

        m_slider_value.min = value;

        if (m_slider_value.min > m_slider_value.max)
        {
          if (auto ms = w_maxSlider.lock())
            ms->SetValue(value, true);
        }

        if (m_autosort)
          ThreadedSort();
      }; // std::bind_front(&Gui::SliderChanged, this);

      maxSlider->onValueChange =
          [this, w_maxSliderText = std::weak_ptr(maxSliderText),
           w_minSlider = std::weak_ptr(minSlider)](int value)
      {
        if (auto text = w_maxSliderText.lock())
          text->setText(std::format("Max: {:>3}°", value));

        m_slider_value.max = value;

        if (m_slider_value.max < m_slider_value.min)
        {
          if (auto ms = w_minSlider.lock())
            ms->SetValue(value, true);
        }

        if (m_autosort)
          ThreadedSort();
      };
    }

    // spacer
    vb->addElement<sui::Box>()->SetSize(sui::Sizemode_t::STRETCH,
                                        sui::Sizemode_t::STRETCH);

    m_infoText = vb->addElement<sui::TextLabel>("");

    // autosorting checkbox
    {
      auto hb = vb->addElement<sui::Box>();
      auto chBox = hb->addElement<sui::CheckBox>(false);
      chBox->SetSize(BUTTON_HEIGHT, BUTTON_HEIGHT);
      chBox->onChange = [this](bool value) { m_autosort = value; };
      // chBox->SetMargin(DEFAULT_MARGIN);

      hb->addElement<sui::TextLabel>("Autosort");
    }
  }

  m_texturerect = hb->addElement<sui::ZoomableTextureRect>();
  m_texturerect->SetSize(sui::Sizemode_t::STRETCH, sui::Sizemode_t::STRETCH);
  // "sending" a resize event to update UI layout
  {
    SDL_Event fake_event;
    fake_event.type = SDL_EVENT_WINDOW_RESIZED;
    fake_event.window.data1 = width;
    fake_event.window.data2 = height;
    m_uiManager->handleEvent(fake_event);
  }

  m_thread = std::jthread(
      [this](std::stop_token token)
      {
        // run, until stop is requested
        while (!token.stop_requested())
        {
          std::unique_lock task_lock(m_thread_data.task_mutex);

          // wait, until the main thread signals sorting task, or ending
          m_thread_data.cv.wait(
              task_lock,
              [this, &token]()
              {
                return (!m_thread_data.task.is_done) ||
                       DEBUG_Camera.is_on || // if the camera is set to on, we
                                             // have to start the camera
                       token.stop_requested();
              });

          // if stop is requested, we quit
          if (token.stop_requested())
            return;

          if (DEBUG_Camera.is_on)
          {
            // DONT FORGET TO UNLOCK
            task_lock.unlock();
            CameraLoop(token);
          }
          else
          {
            auto task = m_thread_data.task;
            // mark the task as done, so the main thread can already queue a
            // next one
            m_thread_data.task.is_done = true;
            task_lock.unlock();

            // COPY the image
            //
            // For now, we assume that locking of the original image is not
            // needed, as loading an image is really slow (user has to open
            // filepicker)
            ImageData sort_copy = m_original_image;

            // now lock the image AND the original image

            BaseImageSorter sorter(task);
            sorter.RunTask(sort_copy, m_reverse_sorting);

            // now, we lock to replace the result image
            {
              std::lock_guard image_lock(m_thread_data.image_mutex);
              m_sorted_image = std::move(sort_copy);
            }

            m_thread_data.state = State::DONE;
          }
        }
      });
}

void Gui::CameraLoop(std::stop_token token)
{
  // setup camera
  SDL_CameraID *devices;
  int devcount = 0;
  devices = SDL_GetCameras(&devcount);
  if (devices == nullptr)
  {
    SDL_Log("Couldn't enumerate camera devices: %s", SDL_GetError());
  }
  else if (devcount == 0)
  {
    SDL_Log("Couldn't find any camera devices! Please connect a camera and"
            "try again.");
    SDL_free(devices);
  }
  else
  {
    SDL_CameraSpec spec = {.format = SDL_PIXELFORMAT_RGB24};
    DEBUG_Camera.cam = SDL_OpenCamera(devices[0], &spec);
    SDL_free(devices);

    if (DEBUG_Camera.cam == nullptr)
    {
      sui::Logger::Error("Unable to open camera: {}", SDL_GetError());
    }
    else
    {
      sui::Logger::Debug("Camera '{}' started successfully!\n",
                         SDL_GetCameraName(SDL_GetCameraID(DEBUG_Camera.cam)));
    }
    // TODO: camera allowed event probably should be handled!
  }

  while (DEBUG_Camera.is_on && !token.stop_requested())
  {
    Uint64 timestamp = 0;
    SDL_Surface *frame = SDL_AcquireCameraFrame(DEBUG_Camera.cam, &timestamp);
    if (frame)
    {
      ImageData image = ImageData::copyFromSurface(frame);
      SDL_ReleaseCameraFrame(DEBUG_Camera.cam, frame);

      // now, onto sorting

      // first, we aquire the task to sort by
      // std::unique_lock lock(m_thread_data.task_mutex);
      SortTask task = {
          .hue_values = {.min = m_slider_value.min, .max = m_slider_value.max},
          .sort_direction = m_sort_direction};
      // lock.unlock();

      // then, we do the sorting itself
      BaseImageSorter sorter(task);
      sorter.RunTask(image, m_reverse_sorting);

      // finally, we move the image to the main thread
      std::lock_guard image_lock(m_thread_data.image_mutex);
      m_sorted_image = std::move(image);
      m_thread_data.state = State::DONE;
    }
    SDL_Delay(20);
  }

  SDL_CloseCamera(DEBUG_Camera.cam);
  DEBUG_Camera.cam = nullptr;
}

Gui::~Gui()
{
  // unload original image
  // UnloadImage();

  // IMPORTANT: all shared pointers have to be destroyed BEFORE the uimanager
  // gets destroyed!
  m_dropdown.reset();
  m_texturerect.reset();
  m_infoText.reset();

  // then we wait for the thread to finish
  m_thread.request_stop();
  m_thread_data.cv.notify_one();
  m_thread.join();

  // finally we destroy the ui manager
  m_uiManager.reset();

  SDL_DestroyRenderer(m_renderer);
  SDL_DestroyWindow(m_window);
}

void Gui::Update()
{
  // DEBUG: camera stuff
  // {
  //   Uint64 timestamp = 0;
  //   SDL_Surface *frame = SDL_AcquireCameraFrame(DEBUG_Camera.cam,
  //   &timestamp); if (frame)
  //   {
  //     m_original_image = ImageData::copyFromSurface(frame);
  //     SDL_ReleaseCameraFrame(DEBUG_Camera.cam, frame);
  //
  //     ThreadedSort();
  //   }
  // }

  // if sorting is done, get the thread's result
  if (m_thread_data.state == State::DONE)
  {
    std::unique_lock lock(m_thread_data.image_mutex, std::defer_lock);

    // we only try to lock here, if it didn't work, try again next iteration
    if (lock.try_lock())
    {
      m_thread_data.state = State::IDLE;
      m_texturerect->setTexture(m_renderer, m_sorted_image.toSurface(),
                                SDL_SCALEMODE_NEAREST, false);
    }
  }

  SDL_Event event;
  while (SDL_PollEvent(&event))
  {
    if (event.type == SDL_EVENT_QUIT)
    {
      m_isRunning = false;
    }
    else if (m_uiManager->isEventRelevant(event))
    {
      m_uiManager->handleEvent(event);
    }
  }

  {
    auto [r, g, b, a] = sui::Color::CLEAR_COLOR;
    SDL_SetRenderDrawColor(m_renderer, r, g, b, a);
  }
  SDL_RenderClear(m_renderer);

  m_uiManager->draw(m_renderer);

  SDL_RenderPresent(m_renderer);
  SDL_Delay(20);
}

void Gui::LoadImage(const std::string &path)
{
  m_original_image = ImageData(path);
  if (m_original_image.pixels)
  {
    m_texturerect->setTexture(m_renderer, m_original_image.toSurface());
  }
}

void Gui::RunSort()
{
  if (!m_original_image.pixels)
  {
    sui::Logger::Warn("Load an image before sorting!");
    return;
  }

  // passing NULL is fine
  m_sorted_image = m_original_image;

  if (!m_sorted_image.pixels)
  {
    sui::Logger::Error("Unable to copy image");
    return;
  }

  SortTask task{
      // .image = m_sorted_image,
      .hue_values = {.min = m_slider_value.min, .max = m_slider_value.max},
      .is_done = false};

  BaseImageSorter sorter(task);
  Timer t;
  sorter.RunTask(m_sorted_image, m_reverse_sorting);
  auto msg = std::format("Sorting took {}", t.get());
  sui::Logger::Info("{}", msg);
  m_infoText->setText(msg);

  m_texturerect->setTexture(m_renderer, m_sorted_image.toSurface());
}

void Gui::ThreadedSort()
{
  if (!m_original_image.pixels)
  {
    sui::Logger::Warn("Load an image before sorting!");
    return;
  }
  // first, set new task using the mutex
  {
    std::lock_guard lock(m_thread_data.task_mutex);
    m_thread_data.task = SortTask{
        // .image = m_original_image,
        .hue_values = {.min = m_slider_value.min, .max = m_slider_value.max},
        .sort_direction = m_sort_direction,
        .is_done = false,
    };
  }

  // now wake up thread
  m_thread_data.cv.notify_one();
}

void Gui::SaveImage(const std::string &filename)
{
  if (m_sorted_image.pixels == nullptr && m_original_image.pixels == nullptr)
  {
    sui::Logger::Warn("No image to save!");
    return;
  }

  // save original, if not sorted yet
  try
  {
    m_sorted_image.write_to_file(filename);
  }
  catch (std::runtime_error &e)
  {
    sui::Logger::Error("{}", e.what());
  }
}
