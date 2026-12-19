#pragma once
#include "json.hpp"
#include <algorithm>
#include <array>
#include <string>

struct ProblemMedia
{
	std::string image, audio;
	std::array<std::string, 4> images{};
	bool operator==(const ProblemMedia&) const = default;

	bool empty() const
	{
		return image.empty() && audio.empty() &&
			std::all_of(images.begin(), images.end(), [](const auto& s) { return s.empty(); });
	}

	static std::string mime(const std::string& name)
	{
		if (name.size() < 68 || name[64] != '.' ||
			name.find_first_not_of("0123456789abcdef") != 64) return {};
		const auto ext = name.substr(65);
		if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
		if (ext == "png" || ext == "webp" || ext == "gif") return "image/" + ext;
		if (ext == "mp3") return "audio/mpeg";
		if (ext == "wav" || ext == "ogg") return "audio/" + ext;
		if (ext == "m4a") return "audio/mp4";
		return {};
	}

	bool load(const nlohmann::json& j, bool choice)
	{
		try
		{
			image = j.value("image", std::string{});
			audio = j.value("audio", std::string{});
			images = {};
			if (j.contains("images"))
			{
				if (!choice || !j["images"].is_array() || j["images"].size() != 4) return false;
				j["images"].get_to(images);
			}
			auto valid_image = [](const auto& s) { return s.empty() || mime(s).starts_with("image/"); };
			return valid_image(image) && (audio.empty() || mime(audio).starts_with("audio/"))
				&& std::all_of(images.begin(), images.end(), valid_image);
		}
		catch (const nlohmann::json::exception&) { return false; }
	}

	nlohmann::json fields() const
	{
		auto j = nlohmann::json::object();
		if (!image.empty()) j["image"] = image;
		if (!audio.empty()) j["audio"] = audio;
		if (images != std::array<std::string, 4>{}) j["images"] = images;
		return j;
	}
};

struct ProblemMetadata
{
	std::string status = "ready";
	std::string source, pending_media;
	ProblemMedia media;
	bool operator==(const ProblemMetadata&) const = default;

	// Until the competition renderer supports media (#58), a ready record
	// can be reviewed but must not consume a text-only draw slot.
	bool drawable() const
	{
		return status == "ready" && pending_media.empty() && media.empty();
	}

	bool load(const nlohmann::json& j, bool choice)
	{
		try
		{
			source = j.value("source", std::string{});
			status = j.value("status", std::string(source == "ai" ? "draft" : "ready"));
			pending_media = j.value("pending_media", std::string{});
			return (status == "draft" || status == "ready") && source.size() <= 64 &&
				(pending_media.empty() || (status == "draft" && (pending_media == "image" || pending_media == "audio")))
				&& media.load(j, choice);
		}
		catch (const nlohmann::json::exception&) { return false; }
	}

	void write(nlohmann::json& j) const
	{
		if (status != "ready" || !source.empty()) j["status"] = status;
		if (!source.empty()) j["source"] = source;
		if (!pending_media.empty()) j["pending_media"] = pending_media;
		j.update(media.fields());
	}
};
