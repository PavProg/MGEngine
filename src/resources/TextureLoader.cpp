#include "TextureLoader.hpp"
#include "logger/logger.hpp"

#include "stb/stb_image.h"

#include <memory>

namespace TextureLoader {
	bool ParseToData(const std::string& path, TextureData& out) {
		stbi_set_flip_vertically_on_load_thread(true);

		int w, h, ch;
		std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels(
			stbi_load(path.c_str(), &w, &h, &ch, 0), stbi_image_free);
		if (!pixels) {
			Logger::Error(std::string("TextureLoader::ParseToData: stbi_load failed for ")
				+ path + " (" + (stbi_failure_reason() ? stbi_failure_reason() : "?") + ")");
			return false;
		}

		out.width = w;
		out.height = h;
		out.channels = ch;
		const auto size = static_cast<std::size_t>(w) * h * ch;
		out.pixels.assign(pixels.get(), pixels.get() + size);
		out.filter = TextureFilter::Nearest;
		out.wrap = TextureWrap::Repeat;

		return true;
	}
}
