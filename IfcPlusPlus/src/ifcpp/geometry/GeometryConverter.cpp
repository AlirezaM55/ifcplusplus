/* -*-c++-*- IfcQuery www.ifcquery.com
*
MIT License

Copyright (c) 2017 Fabian Gerold

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#include "IncludeCarveHeaders.h"
#include "GeometryConverter.h"


/*\brief method convertGeometry: Creates geometry for Carve from previously loaded BuildingModel model.
**/
void
GeometryConverter::convertGeometry()
{
	progressTextCallback("Creating geometry...");
	progressValueCallback(0, "geometry");
	printToDebugLog(__FUNC__, "start converting");
	m_product_shape_data.clear();
	m_map_outside_spatial_structure.clear();
	m_setResolvedProjectStructure.clear();
	m_representation_converter->clearCache();
	m_clear_memory_immedeately = false;

	if (!m_ifc_model)
	{
		return;
	}

	shared_ptr<ProductShapeData> ifcProjectData;
	std::vector<shared_ptr<IfcObjectDefinition> > vecObjectDefinitions;
	getAllObjectDefinitions(vecObjectDefinitions, ifcProjectData);

	// create geometry for for each IfcProduct independently, spatial structure will be resolved later
	const int num_object_definitions = (int)vecObjectDefinitions.size();

	std::mutex writelock_map, writelock_ifc_project, writelock_err;
	int ii = 0;
	FOR_EACH_LOOP vecObjectDefinitions.begin(), vecObjectDefinitions.end(), [&](shared_ptr<IfcObjectDefinition>& object_def) {

		if (m_ifc_model->isLoadingCancelled())
		{
			return;
		}

		const int tag = object_def->m_tag;
		std::string guid;
		if (object_def->m_GlobalId)
		{
			guid = object_def->m_GlobalId->m_value;
		}

		shared_ptr<ProductShapeData> product_geom_input_data = make_shared<ProductShapeData>(guid);
		product_geom_input_data->m_ifc_object_definition = object_def;

		// TODO: check for equal product shapes: each representation and each item must be equal, also openings must be equal: m_HasOpenings_inverse
		uint32_t classID = object_def->classID();
		std::stringstream thread_err;
#ifdef _DEBUG
		std::string className = IFC4X3::EntityFactory::getStringForClassID(classID);
#endif
		if (m_geom_settings->skipRenderObject(classID))
		{
			// IFC type is defined to be filtered out
			return;
		}

		if (classID == IFCPROJECT)
		{
			std::lock_guard<std::mutex> lock(writelock_ifc_project);
			ifcProjectData = product_geom_input_data;
		}

		try
		{
			convertIfcProductShape(product_geom_input_data);
		}
		catch (BuildingException& e)
		{
			thread_err << e.what();
		}
		catch (carve::exception& e)
		{
			thread_err << e.str();
		}
		catch (std::exception& e)
		{
			thread_err << e.what();
		}
		catch (...)
		{
			thread_err << "undefined error, product id " << tag;
		}

		{
			std::lock_guard<std::mutex> lock(writelock_map);
			m_product_shape_data[guid] = product_geom_input_data;
		}

		if (thread_err.tellp() > 0)
		{
			messageCallback(thread_err.str().c_str(), StatusCallback::MESSAGE_TYPE_ERROR, __FUNC__);
		}

		// progress callback
		double progress = (double)ii / (double)num_object_definitions;
		sendProgress(progress);
		++ii;
	});

	// subtract openings in assemblies etc, in case the opening is attached at the top level
	ii = 0;
	FOR_EACH_LOOP vecObjectDefinitions.begin(), vecObjectDefinitions.end(), [&](shared_ptr<IfcObjectDefinition>& object_def) {
		std::string guid;
		if (object_def->m_GlobalId)
		{
			guid = object_def->m_GlobalId->m_value;
		}
		auto it_find = m_product_shape_data.find(guid);
		if (it_find != m_product_shape_data.end())
		{
			shared_ptr<ProductShapeData> product_geom_input_data = it_find->second;
			subtractOpeningsInRelatedObjects(product_geom_input_data);
		}

		double progress = 0.8 + 0.1* (double)ii / (double)num_object_definitions;
		sendProgress(progress);
		++ii;
	});

	if (m_ifc_model->isLoadingCancelled())
	{
		m_product_shape_data.clear();
		return;
	}

	try
	{
		// now resolve spatial structure
		if (ifcProjectData)
		{
			fixModelHierarchy();

			// resove spatial structure first (IfcBuilding->IfcBuildingStorey->IfcBuildingElement)
			resolveProjectStructure(ifcProjectData, false);
			// resove secondary structure (IfcRelConnectsPortToElement etc)
			resolveProjectStructure(ifcProjectData, true);
		}

		// check if there are entities that are not in spatial structure
		for (auto it_product_shapes = m_product_shape_data.begin(); it_product_shapes != m_product_shape_data.end(); ++it_product_shapes)
		{
			shared_ptr<ProductShapeData> product_shape = it_product_shapes->second;
			if (!product_shape)
			{
				continue;
			}

			if (!product_shape->m_added_to_spatial_structure)
			{
				if (!product_shape->m_ifc_object_definition.expired())
				{
					shared_ptr<IfcObjectDefinition> ifc_object_def(product_shape->m_ifc_object_definition);

					if (m_geom_settings->skipRenderObject(ifc_object_def->classID()))
					{
						continue;
					}
					std::string guid;

					if (ifc_object_def->m_GlobalId)
					{
						guid = ifc_object_def->m_GlobalId->m_value;
					}

					shared_ptr<IfcTypeObject> typeObject = dynamic_pointer_cast<IfcTypeObject>(ifc_object_def);
					if (typeObject)
					{
						continue;
					}

					if (guid.size() >= 18)
					{
						shared_ptr<IfcRoot> ifc_object_def_as_root = ifc_object_def;
						m_map_outside_spatial_structure[guid] = ifc_object_def_as_root;
					}
					else
					{
						std::cout << "guid invalid: " << guid << std::endl;
					}
				}
			}
		}
	}
	catch (BuildingException& e)
	{
		messageCallback(e.what(), StatusCallback::MESSAGE_TYPE_ERROR, "");
	}
	catch (std::exception& e)
	{
		messageCallback(e.what(), StatusCallback::MESSAGE_TYPE_ERROR, "");
	}
	catch (...)
	{
		messageCallback("undefined error", StatusCallback::MESSAGE_TYPE_ERROR, __FUNC__);
	}

	m_representation_converter->clearCache();
	progressTextCallback("Loading file done");
	progressValueCallback(1.0, "geometry");
}