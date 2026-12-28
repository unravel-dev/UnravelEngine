#pragma once

#include <engine/rendering/model.h>

#include <cstdint>
#include <vector>

namespace unravel
{

/**
 * @brief Writes a model's pose again over the one it holds, and finds what became of it on the way.
 *
 * The pose keeps its memory, so a model that moves allocates nothing, and its matrices stay where the draws point at
 * them. The matrices the pose had last frame are kept true to it: a place that has no last frame, because it was hidden
 * or the submeshes name other transforms now, is left where it is. One writer serves many models in turn: only its
 * scratch lasts.
 */
class submesh_pose_writer
{
public:
    /// Starts writing @p pose, of a model of @p submesh_count submeshes that had the matrices @p previous last frame. The
    /// pose holds a mix of the old and the new one until finish().
    void begin(submesh_pose_mat4& pose, std::vector<math::mat4>& previous, size_t submesh_count)
    {
        pose_ = &pose;
        previous_ = &previous;
        transform_count_ = 0;
        place_counts_.assign(submesh_count, 0);
        is_remapped_ = pose.submesh_to_transform_indices.size() != submesh_count;
        is_changed_ = is_remapped_;
        pose.submesh_to_transform_indices.resize(submesh_count);
    }

    /// Adds a transform for map_submesh to name. @return Its index.
    auto add_transform(const math::mat4& transform) -> uint32_t
    {
        auto& transforms = pose_->transforms;
        if(transform_count_ == transforms.size())
        {
            transforms.emplace_back(transform);
            is_changed_ = true;
        }
        else if(transforms[transform_count_] != transform)
        {
            transforms[transform_count_] = transform;
            is_changed_ = true;
        }
        return transform_count_++;
    }

    /// Adds a place submesh @p submesh_index, one of the model's, is drawn at.
    void map_submesh(uint32_t submesh_index, const submesh_pose_mat4::transform_index& placed)
    {
        auto& places = pose_->submesh_to_transform_indices[submesh_index];
        const uint32_t place = place_counts_[submesh_index]++;
        if(place == places.size())
        {
            places.emplace_back(placed);
            is_remapped_ = true;
        }
        else
        {
            auto& held = places[place];
            is_remapped_ = is_remapped_ || held.index != placed.index;
            is_changed_ = is_changed_ || held.active != placed.active || held.casts_shadow != placed.casts_shadow;
            if(!held.active && placed.active && placed.index < previous_->size())
            {
                (*previous_)[placed.index] = pose_->transforms[placed.index];
            }
            held = placed;
        }
    }

    /// Ends the pose: what it held past the places and transforms written goes.
    void finish()
    {
        auto& mapping = pose_->submesh_to_transform_indices;
        for(size_t submesh_index = 0; submesh_index < place_counts_.size(); ++submesh_index)
        {
            auto& places = mapping[submesh_index];
            if(places.size() != place_counts_[submesh_index])
            {
                places.resize(place_counts_[submesh_index]);
                is_remapped_ = true;
            }
        }
        if(pose_->transforms.size() != transform_count_)
        {
            pose_->transforms.resize(transform_count_);
            is_changed_ = true;
        }
        is_changed_ = is_changed_ || is_remapped_;
        if(is_remapped_)
        {
            previous_->clear();
        }
    }

    /// Whether the pose became another: it places something elsewhere, or draws other places. After finish().
    auto is_changed() const -> bool
    {
        return is_changed_;
    }

private:
    submesh_pose_mat4* pose_{};
    std::vector<math::mat4>* previous_{};
    uint32_t transform_count_{0};
    /// The places written so far, for each submesh.
    std::vector<uint32_t> place_counts_;
    bool is_changed_{false};
    /// The submeshes name other transforms than they did.
    bool is_remapped_{false};
};

} // namespace unravel
