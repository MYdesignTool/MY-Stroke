(function () {
    var command = 'MY Stroke - Composition Pixels';
    var strokeMatch = 'MY Contour Studio';
    var effectGroup = 'ADBE Effect Parade';
    var compositingGroup = 'ADBE Effect Built In Params';
    var effectOpacity = 'ADBE Effect Mask Opacity';
    var controlIds = ['0001', '0002', '0003', '0004', '0005', '0006', '0008', '0009', '0011', '0012'];

    function require(condition, message) {
        if (!condition) { throw new Error(message); }
    }

    function checkProperties(group) {
        if (!group) { return; }
        for (var i = 1; i <= group.numProperties; ++i) {
            var property = group.property(i);
            if (!property) { continue; }
            if (property.propertyType !== PropertyType.PROPERTY) {
                checkProperties(property);
            } else {
                require(!property.canSetExpression || !property.expressionEnabled,
                    '所选图层有启用的表达式，预合成会改变表达式的图层或合成上下文。');
                if (property.propertyValueType === PropertyValueType.LAYER_INDEX) {
                    require(property.numKeys === 0 && property.value <= 0,
                        '所选图层的效果引用了当前合成中的其他图层。');
                }
            }
        }
    }

    function getComposition() {
        var comp = app.project && app.project.activeItem;
        require(comp instanceof CompItem && comp.selectedLayers.length === 1,
            '请在合成时间轴中选中一个 2D 栅格素材图层。');
        return comp;
    }

    function checkLayer(comp, layer) {
        require(layer instanceof AVLayer && layer.source instanceof FootageItem && layer.hasVideo &&
            !layer.threeDLayer && !layer.adjustmentLayer && !layer.guideLayer && !layer.collapseTransformation,
            '请选择一个普通 2D 栅格素材图层。');
        require(layer.enabled && !layer.locked, '请打开图层可见性并解锁。');
        require(layer.blendingMode === BlendingMode.NORMAL && !layer.preserveTransparency && !layer.solo,
            '所选图层须使用正常混合模式，并关闭独奏和保留底层透明度。');
        require(!layer.parent && !layer.hasTrackMatte && !layer.isTrackMatte,
            '所选图层须独立使用，不能有父图层或轨道遮罩。');
        for (var i = 1; i <= comp.numLayers; ++i) {
            var parent = comp.layer(i).parent;
            require(!parent || parent.index !== layer.index, '其他图层将所选图层用作父级。');
        }

        var styles = layer.property('ADBE Layer Styles');
        if (styles) {
            for (var j = 1; j <= styles.numProperties; ++j) {
                var style = styles.property(j);
                require(!style || !style.canSetEnabled || !style.enabled,
                    '所选图层已有图层样式。图层样式可以受到合成里其他图层的影响。');
            }
        }
        checkProperties(layer.property('ADBE Transform Group'));
        checkProperties(layer.property('ADBE Mask Parade'));
        checkProperties(layer.property(effectGroup));
        var remap = layer.property('ADBE Time Remapping');
        require(!remap || !remap.expressionEnabled,
            '所选图层的时间重映射有启用的表达式。');
    }

    function readControl(property) {
        require(property && (!property.canSetExpression || !property.expression),
            '已有描边参数包含表达式，无法迁移到预合成外层。');
        var control = { keys: [] };
        if (property.numKeys === 0) {
            control.value = property.value;
            return control;
        }
        for (var i = 1; i <= property.numKeys; ++i) {
            var key = {
                time: property.keyTime(i), value: property.keyValue(i),
                inType: property.keyInInterpolationType(i), outType: property.keyOutInterpolationType(i),
                label: property.keyLabel(i)
            };
            if (key.inType === KeyframeInterpolationType.BEZIER || key.outType === KeyframeInterpolationType.BEZIER) {
                key.inEase = property.keyInTemporalEase(i);
                key.outEase = property.keyOutTemporalEase(i);
                key.continuous = property.keyTemporalContinuous(i);
                key.autoBezier = property.keyTemporalAutoBezier(i);
            }
            control.keys.push(key);
        }
        return control;
    }

    function writeControl(property, control) {
        if (control.keys.length === 0) {
            property.setValue(control.value);
            return;
        }
        var i;
        for (i = 0; i < control.keys.length; ++i) {
            property.setValueAtTime(control.keys[i].time, control.keys[i].value);
        }
        for (i = 0; i < control.keys.length; ++i) {
            var keyIndex = i + 1;
            var key = control.keys[i];
            property.setInterpolationTypeAtKey(keyIndex, key.inType, key.outType);
            if (key.inEase) {
                property.setTemporalEaseAtKey(keyIndex, key.inEase, key.outEase);
                if (key.inType === KeyframeInterpolationType.BEZIER && key.outType === KeyframeInterpolationType.BEZIER) {
                    property.setTemporalContinuousAtKey(keyIndex, key.continuous);
                    property.setTemporalAutoBezierAtKey(keyIndex, key.autoBezier);
                }
            }
            property.setLabelAtKey(keyIndex, key.label);
        }
    }

    function readExistingStroke(layer) {
        var effects = layer.property(effectGroup);
        require(effects && effects.canAddProperty(strokeMatch),
            '找不到 MY Stroke。请安装插件并重新启动 After Effects。');
        var result = null;
        for (var i = 1; i <= effects.numProperties; ++i) {
            var effect = effects.property(i);
            if (effect.matchName !== strokeMatch) { continue; }
            require(i === effects.numProperties,
                '如要迁移现有描边，请仅保留一个 MY Stroke 并把它放在效果列表末尾。');
            result = { index: i, name: effect.name, enabled: effect.enabled && layer.effectsActive, controls: [] };
            for (var j = 0; j < controlIds.length; ++j) {
                result.controls.push(readControl(effect.property(strokeMatch + '-' + controlIds[j])));
            }
            var compositing = effect.property(compositingGroup);
            if (compositing) {
                var masks = compositing.property('ADBE Effect Mask Parade');
                require(!masks || masks.numProperties === 0, '已有 MY Stroke 的合成选项引用了图层遮罩，无法迁移。');
                var opacity = compositing.property(effectOpacity);
                if (opacity) { result.opacity = readControl(opacity); }
            }
        }
        return result;
    }

    function applyStroke(outerLayer, existing) {
        var stroke = outerLayer.property(effectGroup).addProperty(strokeMatch);
        require(stroke, '无法把 MY Stroke 添加到预合成外层。');
        if (!existing) { return; }
        if (existing.name !== 'Contour Studio') { stroke.name = existing.name; }
        for (var i = 0; i < controlIds.length; ++i) {
            writeControl(stroke.property(strokeMatch + '-' + controlIds[i]), existing.controls[i]);
        }
        if (existing.opacity) {
            writeControl(stroke.property(compositingGroup).property(effectOpacity), existing.opacity);
        }
        stroke.enabled = existing.enabled;
    }

    var changed = false;
    try {
        var comp = getComposition();
        var layer = comp.selectedLayers[0];
        checkLayer(comp, layer);
        var existing = readExistingStroke(layer);
        var index = layer.index;
        var name = layer.name;
        var label = layer.label;

        app.beginUndoGroup(command);
        try {
            var precomp = comp.layers.precompose([index], name + ' - MY Stroke', true);
            changed = true;
            var outer = comp.layer(index);
            require(precomp && outer.source && outer.source.id === precomp.id &&
                precomp.width === comp.width && precomp.height === comp.height,
                'After Effects 返回了意外的预合成尺寸或图层顺序。');
            outer.name = name;
            outer.label = label;
            if (outer.collapseTransformation) { outer.collapseTransformation = false; }

            precomp.motionBlur = comp.motionBlur;
            precomp.shutterAngle = comp.shutterAngle;
            precomp.shutterPhase = comp.shutterPhase;
            precomp.motionBlurSamplesPerFrame = comp.motionBlurSamplesPerFrame;
            precomp.motionBlurAdaptiveSampleLimit = comp.motionBlurAdaptiveSampleLimit;
            precomp.frameBlending = comp.frameBlending;

            applyStroke(outer, existing);
            if (existing) {
                precomp.layer(1).property(effectGroup).property(existing.index).remove();
            }
            outer.selected = true;
        } finally {
            app.endUndoGroup();
        }
    } catch (error) {
        alert(error.message + (changed ? '\n可撤销一次恢复运行前的图层。' : ''), command);
    }
}());
