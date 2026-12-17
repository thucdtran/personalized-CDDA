#pragma once
#ifndef CATA_SRC_RECIPE_DICTIONARY_H
#define CATA_SRC_RECIPE_DICTIONARY_H

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "input_context.h"
#include "recipe.h"
#include "type_id.h"

class JsonArray;
class JsonObject;
class JsonOut;
class Character;

class recipe_dictionary
{
        friend class Item_factory; // allow removal of blacklisted recipes
        friend recipe_id;

    public:
        /** Returns all recipes that can be automatically learned */
        const std::set<const recipe *> &all_autolearn() const {
            return autolearn;
        }

        /** Returns all recipes that are nested categories */
        const std::set<const recipe *> &all_nested() const {
            return nested;
        }

        /** Returns all blueprints */
        const std::set<const recipe *> &all_blueprints() const {
            return blueprints;
        }

        std::map<recipe_id, const recipe *> find_obsoletes( const itype_id &item_id ) const;

        size_t size() const;
        std::map<recipe_id, recipe>::const_iterator begin() const;
        std::map<recipe_id, recipe>::const_iterator end() const;

        bool is_item_on_loop( const itype_id & ) const;

        /** Returns disassembly recipe (or null recipe if no match) */
        static const recipe &get_uncraft( const itype_id &id );
        /** Returns crafting recipe (or null recipe if no match) */
        static const recipe &get_craft( const itype_id &id );

        static void load_recipe( const JsonObject &jo, const std::string &src );
        static void load_uncraft( const JsonObject &jo, const std::string &src );
        static void load_practice( const JsonObject &jo, const std::string &src );
        static void load_nested_category( const JsonObject &jo, const std::string &src );

        static void finalize();
        static void check_consistency();
        static void reset();

    protected:
        /**
         * Remove all recipes matching the predicate
         * @warning must not be called after finalize()
         */
        static void delete_if( const std::function<bool( const recipe & )> &pred );

        static recipe &load( const JsonObject &jo, const std::string &src,
                             std::map<recipe_id, recipe> &out );

    private:
        std::map<recipe_id, recipe> recipes;
        std::map<recipe_id, recipe> uncraft;
        std::set<const recipe *> autolearn;
        std::set<const recipe *> nested;
        std::set<const recipe *> blueprints;
        std::map<const itype_id, const recipe *> obsoletes;
        std::unordered_set<itype_id> items_on_loops;

        static void finalize_internal( std::map<recipe_id, recipe> &obj );
        void find_items_on_loops();
};

extern recipe_dictionary recipe_dict;

class recipe_subset
{
    public:
        recipe_subset() = default;
        recipe_subset( const recipe_subset &src, const std::vector<const recipe *> &recipes );
        /**
         * Include a recipe to the subset.
         * @param r recipe to include
         * @param custom_difficulty If specified, it defines custom difficulty for the recipe
         */
        void include( const recipe *r, int custom_difficulty = -1 );
        void include( const recipe_subset &subset );
        void remove( const recipe *r );
        /**
         * Include a recipe to the subset. Based on the condition.
         * @param subset Where to included the recipe
         * @param pred Unary predicate that accepts a @ref recipe.
         */
        template<class Predicate>
        void include_if( const recipe_subset &subset, Predicate pred ) {
            for( const recipe * const &elem : subset ) {
                if( pred( *elem ) ) {
                    include( elem );
                }
            }
        }

        /** Check if the subset contains a recipe with the specified id. */
        bool contains( const recipe *r ) const;

        /**
         * Get custom difficulty for the recipe.
         * @return Either custom difficulty if it was specified, or recipe default difficulty.
         */
        int get_custom_difficulty( const recipe *r ) const;

        /** Check if there is any recipes in given category (optionally restricted to subcategory), index which is for nested categories */
        bool empty_category( const crafting_category_id &cat,
                             const std::string &subcat = std::string() ) const;

        /** Get all recipes in given category (optionally restricted to subcategory) */
        std::vector<const recipe *> in_category(
            const crafting_category_id &cat,
            const std::string &subcat = std::string() ) const;

        /** Returns all recipes which could use component */
        const std::set<const recipe *> &of_component( const itype_id &id ) const;

        enum class search_type : int {
            name,
            exclude_name,
            skill,
            primary_skill,
            component,
            tool,
            quality,
            quality_result,
            length,
            volume,
            mass,
            covers,
            layer,
            description_result,
            proficiency,
            difficulty,
            activity_level,
            book
        };

        /** Find marked favorite recipes */
        std::vector<const recipe *> favorite() const;

        /** Find recently used recipes */
        std::vector<const recipe *> recent() const;

        /** Find hidden recipes */
        std::vector<const recipe *> hidden() const;

        /** Find expanded recipes */
        std::vector<const recipe *> expanded() const;

        /** Find recipes matching query (left anchored partial matches are supported). Character is not necessarily needed in all searches */
        std::vector<const recipe *> search(
            std::string_view txt, search_type key = search_type::name,
            const Character *crafter = nullptr,
            const std::function<void( size_t, size_t )> &progress_callback = {} ) const;
        /** Find recipes matching query and return a new recipe_subset */
        recipe_subset reduce(
            std::string_view txt, search_type key = search_type::name,
            const std::function<void( size_t, size_t )> &progress_callback = {} ) const;
        recipe_subset reduce(
            std::string_view txt, const Character &crafter, search_type key = search_type::name,
            const std::function<void( size_t, size_t )> &progress_callback = {} ) const;
        /** Set intersection between recipe_subsets */
        recipe_subset intersection( const recipe_subset &subset ) const;
        /** Set difference between recipe_subsets */
        recipe_subset difference( const recipe_subset &subset ) const;
        recipe_subset difference( const std::set<const recipe *> &recipe_set ) const;
        /** Find recipes producing the item */
        std::vector<const recipe *> recipes_that_produce( const itype_id &item ) const;

        size_t size() const {
            return recipes.size();
        }

        void clear() {
            index.reset();
            unindexed_category.clear();
            unindexed_component.clear();
            component_answers.clear();
            idents.reset();
            recipes.clear();
        }

        /**
         * Kill switch (CATA_NO_LAZY_RECIPE_INDEX): when off, every include() indexes the recipe
         * by category and component at once, and contains() scans all recipes, as before.
         */
        static bool &lazy_index_enabled();
        /**
         * Kill switch (CATA_NO_KEEP_RECIPE_IDS): when off, include() drops the id set
         * contains() uses, and the next question rebuilds it, as before.
         */
        static bool &keep_ids_enabled();

        std::set<const recipe *>::const_iterator begin() const {
            return recipes.begin();
        }

        std::set<const recipe *>::const_iterator end() const {
            return recipes.end();
        }

    private:
        std::set<const recipe *> recipes;
        std::map<const recipe *, int> difficulties;
        // Recipes by category and by component, built on first query: most subsets (filter
        // results, intermediate unions) are only iterated.  Shared between copies and never
        // changed while shared.  Holds every recipe ever included since the last clear(),
        // remove() included, like the eager index did.
        struct index_data {
            std::map<crafting_category_id, std::set<const recipe *>> category;
            std::map<itype_id, std::set<const recipe *>> component;
        };
        mutable std::shared_ptr<index_data> index;
        // recipes not yet in index->category / index->component (each built on its own use)
        mutable std::vector<const recipe *> unindexed_category;
        mutable std::vector<const recipe *> unindexed_component;
        // of_component() answers worked out without building the whole component index
        // (one item's info asks for one component); dropped when a recipe is included
        mutable std::map<itype_id, std::set<const recipe *>> component_answers;
        index_data &writable_index() const;
        const std::map<crafting_category_id, std::set<const recipe *>> &category_index() const;
        const std::map<itype_id, std::set<const recipe *>> &component_index() const;
        // the ids of `recipes`, for contains() of a recipe object not in `recipes` itself;
        // built on first such query, kept up to date by include() (copied first when a
        // copy of this subset shares it), dropped by remove()
        mutable std::shared_ptr<std::set<recipe_id>> idents;
        mutable input_context ctxt;
};

void serialize( const recipe_subset &value, JsonOut &jsout );
void deserialize( recipe_subset &value, const JsonArray &ja );

#endif // CATA_SRC_RECIPE_DICTIONARY_H
